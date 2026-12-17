import CoreGraphics
import Foundation

@main struct Checks {
  static func main() throws {
    let origin = CGPoint(x: -820, y: 766)
    var drag = PanelDrag(origin: origin, grab: CGPoint(x: 206, y: 582))
    precondition(drag.position(at: CGPoint(x: -615, y: 1349)) == nil)
    precondition(drag.position(at: CGPoint(x: -620, y: 1340)) == CGPoint(x: -826, y: 758))
    precondition(drag.position(at: CGPoint(x: -758, y: 1154)) == CGPoint(x: -964, y: 572))
    precondition(drag.position(at: CGPoint(x: -614, y: 1348)) == origin)
    precondition(drag.position(at: CGPoint(x: 340, y: 720)) == CGPoint(x: 134, y: 138))
    print("PASS live panel movement, click tolerance, reversal and cross-display coordinates")
    let input = """
      DevQ 2  2026-01-01 12:34:00 UTC   8 CPUs, 16.0 GiB RAM
      CPU 93.7%   Load 13.00   Swap I/O 0.2 MiB/s   Swap used 1.9 GiB   Wake delay 2.8 ms   VM pressure 1
      Admission open   Estimated budget 9.9 GiB   Spacing 0.00s
      Running 1   Waiting 1   Priority only 0   Queued since start 1   Released 0   Safety releases 0
      Observing 0   Light 3   Accounted 1   Patterns 8   New observations 3   Optional hints 0
        PID  State       CPU cores    MiB  Prediction        Executable
      43210  waiting         0.00    117  learned  1500M  Example worker  #1  2.4s  memory budget
      43312  running         0.88     32  sample       0M  compiler
      43313  accounted       0.65    128  sample       0M  browser
      """
    let s = Snapshot(input)
    precondition(s.online && s.cores == 8 && s.ram == 16 && s.cpu == 93.7 && s.swap == 0.2)
    precondition(s.budget == 9.9 && s.learned == 8 && s.lag == 2.8 && s.pressure == 1)
    precondition(s.running.count == 1 && s.observed.count == 1 && s.waiting.count == 1)
    precondition(
      s.waiting[0].name == "Example worker" && s.waiting[0].detail.contains("memory budget"))
    precondition(s.initialTab == 1 && s.jobs.count == 2)
    precondition(s.gateTitle == "Memory limit")
    precondition(Snapshot(input.replacingOccurrences(of: "memory budget", with: "spacing out starts")).gateTitle == "Pacing jobs")
    print("PASS a blocked FIFO head cannot display Queue open")
    let browser = Snapshot("""
      DevQ 2  [100 1234 123.1]  2026-01-01 12:34:00 UTC   8 CPUs, 16.0 GiB RAM
      CPU 100.0%   Load 13.00   Swap I/O 0.2 MiB/s   Swap used 1.9 GiB   Wake delay 2.8 ms   VM pressure 1
      Admission paced   Estimated budget 0.1 GiB   Spacing 3.00s
      Running 0   Waiting 0   Priority only 0   Queued since start 1   Released 1   Safety releases 0
      Observing 0   Light 3   Accounted 1   Patterns 8   New observations 3   Optional hints 0   Jobs 71.2%   Other 28.8%   Charged 7.8 GiB
        PID  State       CPU cores    MiB  Prediction        Executable
      43313  accounted       5.70   7987  tree         0M  Google Chrome  [7 processes, parent 9876]
      43789  other           1.13    287  outside      0M  MTLCompilerService
      """)
    precondition(browser.running.isEmpty && browser.jobs.count == 1 && browser.initialTab == 0)
    precondition(browser.jobPercent == 71 && browser.otherPercent == 29 && browser.charged == 7.8)
    precondition(browser.jobs[0].tree && browser.jobs[0].name == "Google Chrome")
    precondition(browser.jobs[0].detail == "7 processes · via PID 9876")
    precondition(browser.others.count == 1 && browser.others[0].id == 43789)
    var system = browser
    system.workers = system.others
    precondition(system.initialTab == 2)
    print("PASS saturated Mac with zero managed workers shows browser jobs and other CPU users")
    var emptyQueue = s
    emptyQueue.workers = s.running
    precondition(emptyQueue.gateTitle == "Queue open" && s.thermal == "unknown")
    for (state, mode, title) in [
      ("serious", "heat", "Thermal hold"), ("critical", "heat", "Critical heat"),
      ("nominal", "lid", "Closed-lid hold"), ("fair", "cooling", "Cooling down")
    ] {
      let power = input.replacingOccurrences(of: "Admission open", with: "Admission waiting")
        .replacingOccurrences(of: "Spacing 0.00s", with: "Spacing 0.00s   Thermal \(state)   Protection \(mode)")
      let view = Snapshot(power)
      precondition(view.gateTitle == title && view.thermal == state && view.pressure == 1)
    }
    print("PASS thermal, lid and cooldown menu states and compatibility with earlier reports")
    precondition(!Snapshot("offline").online)
    let original = Data("load 22 30\nswap 5 37\ncache 300\nwake 4.5\nsafety 240\nnice 10\n".utf8)
    var fields = Limits(original)!
    precondition(fields.valid)
    fields.numbers[0] = 31
    precondition(!fields.valid)
    print("PASS menu status, queue reasons, worker categories, offline state and thresholds")
  }
}
