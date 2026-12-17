"""Summarize the requested window, excluding unexplained gaps and stale history."""
import csv,math,sys,time,statistics
from pathlib import Path
try:
 minutes=int(sys.argv[1])
 if not 1<=minutes<=1440:raise ValueError
except (ValueError,IndexError):
 raise SystemExit("Usage: devq history [minutes from 1 to 1440]")
now=time.time()
rows=[]
for f in ('history.previous.csv','history.csv'):
 if not Path(f).exists():continue
 with open(f) as data:
  for item in csv.DictReader(data):
   try:
    r={k:float(v) for k,v in item.items()}
    if now-minutes*60<r['time']<=now and all(math.isfinite(v) for v in r.values()):rows.append(r)
   except (TypeError,KeyError,ValueError):continue
if not rows:raise SystemExit('No samples in this interval yet.')
rows.sort(key=lambda r:r['time'])
def pct(xs,p):return sorted(xs)[math.ceil(len(xs)*p)-1]
def duration(rs):return sum(r['interval'] for r in rs)
q=[r for r in rows if r['waiting']]
stale=now-rows[-1]['time']
print(f"Last {minutes} min · {duration(rows)/60:.1f} min sampled · {len(rows)} readings · latest {stale:.0f}s ago")
print(f"Time with work waiting {duration(q):.0f}s · longest wait seen {max(x['oldest_s'] for x in rows):.1f}s")
if q:
 print(f"CPU while waiting, median {statistics.median(r['cpu'] for r in q):.1f}% · budget too small for first job {duration([r for r in q if r['charged_mib']+r['head_mib']>r['budget_mib']]):.0f}s")
power = [r for r in rows if 'thermal' in r]
if power:
 hot = duration(r for r in power if r['thermal'] >= 2)
 lid = duration(r for r in power if r['lid_sleep'])
 cooling = duration(r for r in power if r['cooling'])
 print(f"Power sampled {duration(power)/60:.1f} min · serious or critical heat {hot:.0f}s · closed-lid sleep {lid:.0f}s · cooling {cooling:.0f}s")
print('Counters within continuous sample pairs')
pairs=[(a,b) for a,b in zip(rows,rows[1:]) if b['controller']==a['controller'] and 0<b['time']-a['time']<=15]
print('   '.join(f"{k} {sum(max(b[k]-a[k],0) for a,b in pairs):.0f}" for k in ['admitted','queued','released','safety']))
print('Metric                 median      p95      max')
for k,unit in [('cpu','%'),('system','%'),('load',''),('swap_io','MiB/s'),('wake_ms','ms'),('pressure',''),('active',''),('waiting',''),('budget_mib','MiB'),('charged_mib','MiB'),('cache_mib','MiB')]:
 xs=[r[k] for r in rows]
 print(f"{k+' '+unit:21s} {statistics.median(xs):7.1f} {pct(xs,.95):8.1f} {max(xs):8.1f}")
print('Local time    CPU%   Load   Swap MiB/s    Wake ms  Max waiting   Sampled')
for j in range(0,minutes,5):
 t=now-(minutes-j)*60;rs=[r for r in rows if t<r['time']<=t+300]
 if not rs:continue
 print(time.strftime('%H:%M:%S',time.localtime(t)),f"  {statistics.mean(r['cpu'] for r in rs):6.1f} {statistics.mean(r['load'] for r in rs):6.1f} {statistics.mean(r['swap_io'] for r in rs):12.1f} {statistics.mean(r['wake_ms'] for r in rs):10.1f} {max(r['waiting'] for r in rs):12.0f} {duration(rs):8.0f}s")
