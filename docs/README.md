# DevQ user guide

DevQ keeps a per-user queue for background work on a Mac. It watches new processes across projects. It can also show live CPU history, memory headroom, paging, scheduling delay and individual workers in a native macOS menu bar panel.

## Install on a new Mac

Use an Apple silicon Mac running macOS 13 or later with the Apple Command Line Tools, including Clang and Python 3. From the extracted DevQ folder in your normal login session, run

```sh
sh test.sh
sh install.sh
sh menu/install.sh
~/.local/bin/devq status
```

The tests build locally, run a private queue with disposable workers and simulated pressure, then check installation in a temporary home. They use a small amount of real CPU and memory. The installer compiles for arm64, reads the machine's logical CPU count and physical RAM, creates a private state directory, and starts a LaunchAgent for the logged-in user. It does not use sudo or change your shell. It refuses to replace an existing installation or state directory.

## Terminal commands

| Command | Result |
| --- | --- |
| `~/.local/bin/devq status` | Current load, thermal state, queue, predictions and workers. Exit 3 means the report is stale or unavailable. |
| `~/.local/bin/devq wait browser` | Wait for capacity before one automated browser launch. Start only on exit 0. |
| `~/.local/bin/devq preview` | About two seconds of read-only sampling, including light jobs |
| `~/.local/bin/devq history 30` | Utilization, pressure and time spent waiting over the last 30 minutes |
| `~/.local/bin/devq reload` | Validate and apply policy and optional profiles without releasing the queue |
| `~/.local/bin/devq off` | Release held workers and disable the login service |
| `~/.local/bin/devq on` | Start and enable the service |

Use the short command `devq` if `~/.local/bin` is already on your PATH. The source and controller live in `~/.local/share/devq`. The login item is `~/Library/LaunchAgents/local.devq.agent.plist`. All scheduler state lives in `~/.local/state/devq`.

## Menu bar

**Keep DevQ in view** by dragging the grip or title away from the menu bar. The panel floats above other windows and stays live. Drag the same area to move it. Close it with **×** and click **Q** to open it back in the menu bar.

Choose the Q in the menu bar. Its number is the count of waiting workers. The menu follows the system appearance. It reads the local controller every two seconds. The graph shows the last 5, 15 or 60 minutes and leaves gaps during sleep. **Mac CPU** measures the whole machine.

- **Jobs** and **Other** show user-mode CPU for tracked work and the rest of your account. The Other tab lists the eight busiest processes above the display threshold.
- **System** measures time in the kernel, including system calls made by your jobs. **Unassigned** covers other accounts, short-lived work and missing samples. The split is estimated over a four-second smoothing window.
- **Waiting** shows each hold’s reason, position and duration. Individual process rows include kernel time, so they can exceed the user-mode share above the chart.

**Jobs/min** counts managed workers that exited in the last 60 seconds, including failures. It excludes canceled waiters, observed helpers and browser or Git launch permissions. It resets when the controller restarts. The same count appears as `Completed/min` in `devq status`.

Scroll for more workers, or right-click to copy a PID. The ellipsis menu shows hardware, load, thermal state and the number of learned patterns.

**Tune the queue** by clicking the mode button at bottom right. Choose **Manual** to edit thresholds, then **Apply**. Pace sets the point where DevQ starts spacing out new jobs. Hold sets the upper threshold. Load matters under CPU contention. Swap I/O is measured in MiB per second. Increasing the memory reserve leaves more room for other apps. Lowering the wake delay threshold makes the controller more sensitive to scheduling stalls.

DevQ continues reacting to live measurements in both modes. Manual mode saves the previous automatic thresholds in `~/.local/state/devq/policy.automatic`. Reset copies them into the draft. Choose **Automatic** and apply to restore them and release the override. Automatic tuning tools should respect the marker, take an exclusive lock on `tuning.lock`, and recheck before writing. The menu refuses stale edits, requests a hot reload, checks acknowledgement, and attempts rollback on failure. Worker priority and the safeguards on overdue jobs stay in effect.

The menu is optional. On an existing DevQ 2 installation, run only `sh menu/install.sh` from this checkout. It builds locally for Apple silicon using the macOS SDK and Swift compiler, ad hoc signs `~/Applications/DevQ.app` and starts it on login via `~/Library/LaunchAgents/local.devq.menu.plist`. No administrator account is needed. The installer refuses to overwrite an existing menu installation. Quitting the menu leaves the queue running. Reopen the menu from Applications. To build without installing, use `sh menu/build.sh`. A separate Codex review schedule is not required or created.

## Agent awareness

Run `devq run --help` or `devq why --help` for usage. To pass a help flag to a command, use `devq run -- COMMAND --help`.

On a new Mac, run `~/.local/bin/devq agents install` to add a short, removable guidance section to existing local agent profiles. Use `devq agents status` to check coverage or `devq agents remove` to remove the unmodified sections. Run `devq agents install` again for new profiles or to upgrade an unchanged DevQ section. It preserves manual edits. It recognizes the standard Codex profile, T3 Codex accounts, Claude profiles, Gemini, Amp and OpenCode. It respects existing OpenCode fallback to global Claude instructions. It skips symlinks, shared files and modified DevQ sections. No repository edits or shell hooks are needed.

Agents that read this guidance should use `devq run -- COMMAND [ARGS...]` for long checks and builds when compatible with the original task. For example, `devq run -- make test` runs the original command in the caller's directory and preserves its standard input, standard output and exit status. The wrapper checks its own process tree. While DevQ holds a worker it emits a notice on stderr with the PID, position, wait and reason. It repeats a reminder every 20 seconds while waiting and reports when the hold clears. If several workers wait, the wrapper announces the first and updates the notice when that worker changes. Once a hold is announced, a loss of queue data gets a separate warning. Use a direct command and a separate query when exact stderr matters. For buffered tools the agent may see messages only when the tool returns.

- `devq why PID` checks the command and its descendants. Use the local PID of the command or its own wrapper. A tool session ID is a different identifier, and a shared parent can include unrelated jobs.
- `devq why` lists all current holds. Confirm the worker belongs to your command with a PID or parent lookup before attributing a delay to DevQ.
- `devq why --json [PID]` returns `waiting`, `clear` or `unknown` and an array of workers. Exit code 3 means the query could not be verified. A missing, inaccessible or changed PID returns `unknown` with `reason: pid_unavailable`. Check the PID and `devq status`. A clear result only rules out a confirmed DevQ hold at that instant.
- For a confirmed hold, let the original job resume. Avoid a duplicate launch. External timeouts keep counting. If the worker still appears stuck after release, investigate its progress normally.

When a caller cancels the wrapper, it forwards that signal to verified descendants in the child’s process group and then to the child. It checks for surviving work and warns on stderr. Detached processes and tools that ignore signals may survive. Confirm that the original work ended before retrying.

The scheduler publishes a private snapshot of current holds using numeric identities, monotonic timestamps, positions and reasons. Queries verify controller and worker start times and the worker's stopped state. There is no persistent per-command log. DevQ does not inject output into commands launched directly. Existing conversations may retain the instructions they loaded at startup. Support depends on the agent reading and following its local guidance.

## How jobs enter the queue

DevQ checks the current account roughly five times per second. A noninteractive shell, an agent parent, or a headless runner capturing its child's output through a pipe can establish batch work. There is no list of required projects, commands, languages or test frameworks. A weaker match can get lower priority only. DevQ uses worker CPU time and physical footprint to detect expensive jobs. The starting threshold is half a CPU core sustained over a short moving average, or a footprint of 1/64 of physical RAM.

**Agent terminals** require a dedicated foreground session owned by a headless agent. DevQ checks the foreground group and parent identities again before changing priority or pausing a worker. Interactive sessions, watch modes, Git transfers, running parents and socket owners stay protected.

**Script helpers** can appear with their parent as one row when the parent has exactly one attached, passive child. DevQ still measures each process separately. A worker waiting for admission has its own row.

**Automated browsers** are measured together with their helpers. DevQ looks for a batch or agent launch with a headless flag or automation pipe. A browser that has lost its launcher must lead its own session and show both signals. A debugging port alone is insufficient. DevQ never pauses a browser tree.

An unfamiliar worker runs for about 1.5 seconds before DevQ can slow it down. A learned or explicitly profiled worker can reserve capacity immediately. DevQ compares birth times with the previous successful scan so a delay in sampling preserves eligibility for new work. When demand fits, work proceeds at lower scheduling priority and can use all available CPU. Under pressure DevQ suspends eligible new leaf processes individually with SIGSTOP. It releases them with SIGCONT as capacity returns. Already admitted work keeps running. A worker that grows expensive later can receive lower priority without being suspended.

DevQ measures CPU use, one-minute load, wired and reclaimable memory, macOS memory pressure, swap space, the rate of swap reads and writes, and excess wake-up delay of a 50 ms timer. Timer delay is a scheduling proxy for responsiveness. It cannot measure what a person sees on screen. Full CPU use alone is fine. Busy CPUs with rising backlog, sustained swapping, shrinking cache under warning pressure, or wake delays reduce the admission budget and increase time between starts. Critical memory pressure closes ordinary admission. The controller re-evaluates the queue each pass. There is no fixed job count.

**Swap traffic** includes both reads and writes. In Automatic mode, when memory pressure is normal and the Mac has spare capacity, DevQ discounts reads that exceed writes. The discount fades as writes or total traffic rise. The hard stop always uses total traffic. Manual mode uses the full rate throughout. Run `devq status` to see both rates.

**Thermal protection** runs in automatic and manual mode. DevQ reads the macOS thermal state on each scan. At fair temperature, small workers can start sooner when the Mac is responsive. In Automatic mode, learned workers up to 1/16 of RAM can also start half an observation window apart when they fit without compression savings and leave the cache reserve intact. Serious or critical heat closes admission. A closed lid also blocks new work when macOS reports that closing it causes sleep or that the Mac has woken without graphics. A docked Mac with full display support can still run jobs. After a hold, DevQ allows four seconds of awake time for conditions to settle before rechecking capacity. Existing jobs and sessions keep running.

The menu header identifies heat, lid and cooldown holds. Use `devq status` for the current state and `devq history 30` for sampled durations. History only covers intervals with data. Brief events can fall between readings.

Workers join the line when they first qualify for admission. A browser launcher can join just before starting Chrome by running `~/.local/bin/devq wait browser`. Both share one queue. The oldest request gets first choice on every scan. Within one scan, process start time breaks ties while browser requests retain connection order. Lower CPU priority affects running workers only. Cancelling a request closes its connection. The next job moves up automatically.

If memory alone blocks the oldest request for four stable seconds, DevQ can **backfill** with the earliest small worker that fits. It keeps the original ticket and wait time for the oldest request. Browser launches can hold first place but cannot jump ahead. Backfills follow the same adaptive spacing as other small workers. A memory warning keeps them at least four seconds apart. Heat, sleep, critical pressure, high load, paging and slow wake-ups still block these starts.

Each backfill can reserve up to 1/32 of RAM. A group can use up to half the spare capacity it started with. New arrivals wait outside that group until it drains and the oldest request has had four quiet seconds to start. DevQ stops adding workers as soon as the oldest request could fit by letting the group finish. `devq status` counts these starts under **Backfilled**.

**Passing a blocked request on a busy Mac.** Backfill needs spare budget and spare CPU. When the oldest request has waited four seconds on the memory budget, memory pressure is normal and CPU is above 65% or load is high, a few small workers can still run beside it, at up to one for every four CPUs. The oldest request can take one of these places if it is small. Each needs at most 1/32 of RAM beyond what it already has in memory, and together they can hold up to 1/16. The Mac must have its full cache reserve plus 1/32 of RAM free. A waiting Git, test or build command can also start this way. Browser launches cannot. Starts keep the normal spacing, which grows with load, and stop when letting these workers finish would make room for the oldest request. Heat, sleep, any memory warning, heavy paging and slow wake-ups still block them. They also count under **Backfilled**.

Each browser request asks for one start. DevQ predicts its memory from the largest browser the same script has opened, across checkouts. For an unfamiliar script it uses the footprint of current automated browsers weighted by size, so idle or newly started ones do not hide a large one, with a floor at its heavy-worker threshold. A prediction never exceeds a quarter of RAM. DevQ reserves that amount from the moment it admits the launch until the browser has had two minutes to grow, then moves to actual use. The reservation ends early if the launcher exits, or if no browser appears within 30 seconds. It leaves one observation window between browser starts so it can measure the new load. There is no limit on the number of active browsers. The request appears in Waiting and `devq why`. Only the local controller can admit it. If the controller disconnects, the command exits 3. A client never needs to release a slot.

For automated browsers launched by background jobs, DevQ groups the browser and its helpers in one row with the launcher PID. It charges each process once using its current CPU and memory footprint. Browser processes stay free to run while their combined cost can delay new workers. Personal browser windows stay outside the job budget. Detached services such as macOS Metal compilation contribute to Other because their ownership cannot be established from the process tree.

The initial budget is physical RAM less wired memory and a reserve. New jobs can reserve an estimated peak. The estimate falls toward actual use as a run progresses. Predictions of CPU demand affect spacing during contention. System-wide readings reflect pressure from apps and other accounts even when DevQ cannot control their processes.

High load, paging, slow wake-ups and low cache shrink the budget. When a job would fit the full budget, DevQ names what shrank it, such as **high load**. It says **memory budget** only when memory is the actual limit.

A waiting worker picks up new measurements from matching runs. In automatic mode, a generic hint larger than half the budget can get a single cautious start after four stable seconds if the Mac is cool, responsive and lightly loaded. Only the predicted growth can shrink for this decision, by at most 20%, capped by the cache surplus and 80% of the reserve. Measured footprints and learned peaks keep their full weight. The running job keeps its normal peak reservation as it ramps up. `devq status` counts these starts under **Adjusted hints**.

An idle parent can be waiting for a child in the queue. Paused workers can also have most of their memory compressed. After four quiet seconds, DevQ estimates the cost of nonresident pages for these workers and automated browsers using the Mac’s compression ratio. The discount is capped at system-wide savings. Before waking a worker, DevQ removes it from the estimate and checks its full reservation. Individual rows show full footprints. **Charged** and history include the discount, and the history value for the first job includes the cost of restoring its charge.

**Catching up at fair temperature** requires at least two candidates and 1.5 seconds of responsive, low-load readings in Automatic mode. If CPU stays below 75%, a queued worker or launch can start as little as 0.4 seconds after the previous start. The gap grows as CPU rises. Each job must fit within 1/16 of RAM, leave twice its reservation in spare cache and keep total charges within 75% of the job budget. DevQ checks the Mac between starts. A large start, a probe, a gap in readings or deteriorating conditions reset the faster pacing.

When the queue is long and the Mac is responsive, a small worker (up to 1/32 of RAM) can resume each scan, about 0.2 seconds apart. When temperature is fair or a job needs compression savings to fit, the gap increases from 0.2 to 1.5 seconds as CPU rises from 65% to 95%. At 95% or above, DevQ stops relying on compression savings and spaces queued starts at least 1.5 seconds apart.

**Elevated memory pressure.** When paging is quiet for 1.5 seconds and the Mac has room for at least two more small starts, Automatic mode can shorten the four-second gap to 0.4 seconds for small queued workers. The delay grows as CPU use rises. A large start, a probe or lost headroom resets this speedup.

**Idle parents.** A sleeping process can hold up its own queued child. In Automatic mode, DevQ can use up to half the spare cache above the reserve against that parent's quiet nonresident memory. It subtracts compression savings first and caps the allowance at both the amount of swap in use and 1/16 of RAM. Check `Idle parent allowance` in `devq status`. The allowance disappears when the parent becomes busy, its last queued descendant leaves, or the Mac loses headroom.

**Stalled scripts.** In Automatic mode, a script may be waiting for a paused child while its own memory keeps the queue over budget. After four stable seconds with no other managed work progressing, DevQ can resume one direct child. The oldest eligible dependency gets first choice. For up to one minute, follow-up checks from that same script get preference so it can finish and release memory. The original queue head keeps its place. These starts count under `Probes`.

Recovery requires a responsive Mac, low CPU and paging, and enough cache for the child's estimated cost. At fair thermal pressure it must also preserve the full cache reserve. DevQ limits the allowance to quiet, nonresident parent memory after subtracting existing savings, capped by actual swap use. Critical memory pressure, heat and closed-lid protection still block starts.

**When only free cache holds the first job.** A start that relies on compression savings also needs free cache at fair heat. If that is the only thing holding the first job, small jobs may pass it within the usual limits until their exit would be enough for it.

**Large paused jobs.** Pausing a worker does not free the memory it already has. When the Mac has enough free cache, normal memory pressure and low load, DevQ lets one paused worker of at least 1/64 of RAM finish at a time, wherever it is in the queue.

**Small starts above budget.** Automatic mode can try the first waiting worker after four healthy seconds with normal memory pressure, CPU below 65%, low paging, responsive scheduling and spare cache for twice its reservation. Browser and Git launch requests and optional hints never qualify. A test or build waiting to start can qualify at nominal temperature. The `Probes` count includes these starts.

* A learned worker can use up to 1/64 of RAM. After it finishes, another small learned worker can reuse the healthy readings. The gap scales with the previous reservation from 0.75 to four seconds. Pressure or a sampling gap resets this option.
* A worker without a forecast needs nominal temperature and an observed peak at most 1/128 of RAM. DevQ reserves 1/64 of RAM for the first four seconds and requires a fresh observation window before another probe. An active probe blocks further probes unless it becomes a quiet parent with a queued descendant.

Larger jobs that need compression savings wait at least 1.5 seconds between starts. At fair temperature they wait four seconds. Fair temperature also requires low paging and room for the full cache reserve. A memory warning keeps all starts that rely on compression savings four seconds apart and requires room for at least half the reserve. High swap traffic, high load or slow wake-ups suspend the discount.

## Background tests and Git

DevQ can queue a headless `bun test` runner. Once a test starts, its timeout keeps ticking. DevQ charges the actual usage of its direct helpers and lets them run with the test. Nested test runners and separate sessions remain independently eligible for the queue.

**Wrapped tests and builds wait before they start.** Many test runners open sockets or start helpers within a second. DevQ cannot pause them safely after that, so a parallel batch could start all at once and overload the Mac. `devq run` recognizes common test runners, compilers, build tools and package scripts named after a test, build, check or lint task. This includes commands behind `env`, `timeout` or an inline shell script. They join the shared queue before anything runs, so a test's own timeout does not start until DevQ admits it. Watch modes, servers and unfamiliar commands start at once and are discovered as usual.

One admission covers the command's first heavy worker, including one started by a nested `devq run`. Later workers from the same command queue individually but keep the command's place, so a started build finishes before newer work. DevQ reserves the memory this command needed last time, or what the same command needed in another checkout. With no history it reserves 1/64 of RAM, until that worker appears or 30 seconds pass. Cancelling a waiting command starts nothing. A command keeps waiting through a controller restart. If the controller stays away for 20 seconds, the command starts without it.

Keep the wrapper running until the worker exits. When starting separate test sessions, put the wrapper inside each session. If a launcher exits first, DevQ can still recognize a new headless Bun test session. It leaves watch mode, interactive terminals and unrelated orphan processes alone.

**Expedited commands** go ahead of every other job. Use `devq run --expedite -- COMMAND` for urgent work such as repairing DevQ while its queue is stuck. It covers the command and everything it starts, including compilers that would otherwise queue one by one. Expedited work skips the load, pacing and memory budget checks and keeps its normal CPU priority. Critical memory pressure, serious heat and closed-lid protection still hold it. At most 1/8 of RAM can start this way at once. A larger command or a browser launch waits first in line instead. Expedited jobs are marked in `devq status`. The guidance installed for agents does not mention this option, so ordinary work keeps its turn.

For expensive Git operations, use `devq run -- git fetch` or `devq run -- git log --all`. The wrapper waits in the shared queue before Git starts. A cancelled request starts nothing. A running transfer, maintenance task or nested helper is measured without suspending it mid-operation. A heavy headless read such as a standalone history search can also join the queue automatically. Wrapped pushes wait before Git starts so a heavy pre-push hook can be paced safely. Status checks and commits stay outside this mechanism.

## Protections and limits

* DevQ skips ordinary interactive terminals, recognized agent sessions, interactive apps, shells, traced tasks, already stopped processes and common service or watch modes. Existing work, parents and detected socket owners are accounted for without being suspended. The scheduler only pauses and resumes workers. The command wrapper forwards a caller’s cancellation.
* New tools and agents use structural detection. No observer can reliably distinguish every custom headless session from a batch job. Add an unfamiliar session executable to the optional `agents` file before using it if you want an explicit exclusion. A separate browser or project lock continues to operate.
* This is best-effort admission control. Short commands can finish between readings, a worker may allocate memory during observation, and pausing a process does not free its memory. A job can hold a lock while waiting. External timeouts keep running. Existing work, GUI and terminal jobs, other users and the contents of VMs can bypass admission.
* Four minutes is a review point. Browser launches always need capacity. A suspended worker at the front may discount unused predictions for other jobs only on a cool, responsive Mac with normal memory pressure and adequate cache. Its full forecast must fit alongside current footprints. The controller waits at least four seconds after a start before using this exception. Requests can wait longer while pressure persists.
* The controller checks owner, PID, start time and executable identity. It records held workers. After a crash, an upgrade or `devq restart` the next controller takes them over still paused, in their old order. `devq off` and logging out release them. A worker’s process start time and executable UUID still identify it if the file moves or disappears. Unverified releases stay in the journal for recovery. Turning DevQ off reports a recovery error if any holds remain unresolved. Already lowered priorities remain until those jobs exit.

## Local learning and optional hints

DevQ learns peak CPU, peak memory and running duration for resource-intensive leaf jobs it observes from launch through exit. It excludes time spent waiting. It raises estimates on new peaks and reduces them gradually after lighter runs. It retains up to 8,192 patterns, replaces the least recently updated when full, and discards entries older than 30 days when loading.

Browser predictions use a private hash of the launcher's runtime and script name. Other predictions use a private hash of the executable name, argument structure and working directory identity (device and inode). Separate checkouts learn independently. Similar commands in the same directory can still share a forecast. After upgrading from account-wide predictions, each directory learns afresh. If the directory is unavailable, DevQ relies on live measurements and any optional hints.

All workload classification and forecasting happen on this Mac. No API key, cloud service or menu app is required. The local `patterns` file records numeric estimates, counts, timestamps and hashed keys. DevQ inspects command arguments locally. It does not log command lines or environments. The latest status includes executable names. The summary log `history.csv` contains aggregate measurements about every four seconds. It rotates at 2 MiB and keeps one previous segment. Create the file `no-history` in the state directory to pause aggregate logging. This is separate from workload learning. No network service or scheduled account review is installed by this package.

No profiles are required. In the state directory, an optional `profiles` file accepts one executable basename, peak MiB and CPU cores per line, separated by spaces. For example, an entry for a measured compiler could be `example-compiler 3072 2`. Learned predictions take precedence. The optional `agents` file accepts one extra session executable basename per line, protecting that executable and recognizing its children. Use simple names without spaces. Run `devq reload` after changes.

## Calibration

Each fresh installation starts with ratios derived from observations on one Apple silicon Mac. The generated `policy` shows local thresholds. Load thresholds scale with CPU count, swap rates with RAM, and the reserve starts at 11.9% of RAM. The initial wake delay threshold is 5.6 ms. These are starting estimates. The controller adapts admission continuously to live measurements. The exact slowdown boundary varies with the Mac and other applications.

For manual tuning, compare healthy and slow periods in `devq history 30`. Check whether an idle CPU actually coincided with waiting work, memory headroom and low swap traffic. Change one setting at a time, keep a copy of the previous policy and run `devq reload`. Compare `policy` with `applied` and check fresh samples. The `safety` and `nice` settings apply at service startup only.
