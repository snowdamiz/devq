import CoreGraphics
import Foundation

@main struct Checks {
  static func main() throws {
    let visible = CGRect(x: -1920, y: 20, width: 1920, height: 1030)
    func layout(_ x: CGFloat) -> PanelPlacement {
      PanelPlacement(button: CGRect(x: x, y: 1050, width: 40, height: 30), visible: visible)
    }
    let placement = layout(-520)
    let host = CGRect(origin: placement.hostOrigin, size: PanelPlacement.contentSize(floating: true))
    let popover = CGRect(origin: placement.origin, size: PanelPlacement.contentSize(floating: false))
    precondition(host.height == 596 && popover.height == 578 && host.width == popover.width)
    precondition(host.maxY == popover.maxY && host.minX == popover.minX)
    print("PASS widget grows by its control strip while preserving top edge and content height")
    precondition(placement.origin == CGPoint(x: -695, y: 466))
    precondition(layout(-1920).origin.x == -1914)
    precondition(layout(-40).origin.x == -396)
    let primary = PanelPlacement(
      button: CGRect(x: 695, y: 949, width: 42, height: 33),
      visible: CGRect(x: 0, y: 70, width: 1512, height: 879))
    precondition(primary.origin == CGPoint(x: 521, y: 365))
    print("PASS menu placement within display edges on primary and secondary monitors")
    precondition(!placement.hasDetached(at: placement.origin))
    precondition(!placement.hasDetached(at: CGPoint(x: -694, y: 467)))
    precondition(placement.hasDetached(at: CGPoint(x: -690, y: 466)))
    precondition(placement.hasDetached(at: CGPoint(x: -695, y: 456)))
    precondition(placement.hasDetached(at: primary.origin))
    print("PASS initial positioning and rounding stay attached while a real move detaches")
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
    precondition(s.completedPerMinute == nil)
    precondition(s.jevCandidates == nil && s.jevExclusions == nil && s.jevQueued == nil && s.jevProtected == nil)
    let impact = Snapshot(input.replacingOccurrences(of: "Released 0",
      with: "Released 7   Jev mode observe   Jev candidates 16   Jev exclusions 0   Jev queued 2   Jev protected 3" +
        "   Jev matches 12   Jev agree 3   Jev evidence 1   Jev confidence 2   Jev promotions 3   Completed/min 4"))
    precondition(impact.jevMode == "observe" && impact.jevCandidates == 16 && impact.jevExclusions == 0 && impact.completedPerMinute == 4)
    precondition(impact.jevQueued == 2 && impact.jevProtected == 3)
    precondition(s.jevMatches == nil && !s.jevImpactHelp.contains("cached"))
    precondition(impact.jevMatches == 12 && impact.jevAgree == 3 && impact.jevEvidence == 1 &&
      impact.jevConfidence == 2 && impact.jevPromotions == 3 && impact.jevImpactHelp.contains("12 cached"))
    print("PASS Jev classification counts distinguish zero from an older controller")
    func rate(_ text: String) -> Int? {
      Snapshot(input.replacingOccurrences(of: "Released 0", with: "Released 7   Completed/min \(text)")).completedPerMinute
    }
    precondition(rate("0") == 0 && rate("123") == 123 && rate("-1") == nil && rate("?") == nil)
    print("PASS completed jobs per minute distinguish zero, missing and invalid data")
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
    precondition(browser.systemCPU == nil && browser.unassignedPercent == 0)
    let sample = Snapshot("""
      DevQ 2  2026-01-01 12:34:00 UTC   15 CPUs, 48.0 GiB RAM
      CPU 98.0%   Load 30.00   Swap I/O 45.0 MiB/s   Swap used 3.0 GiB   Wake delay 3.0 ms   VM pressure 2
      Admission waiting   Estimated budget 32.4 GiB   Spacing 1.50s
      Managed 1   Waiting 0
      Observing 0   Light 0   Accounted 1   Patterns 3   Jobs 33.1%   Other 18.4%   System 35.2%   Unassigned 11.3%   Charged 52.2 GiB
        PID  State       CPU cores    MiB  Prediction        Executable
      """)
    precondition(sample.jobPercent == 33 && sample.systemPercent == 35 && sample.otherPercent == 18)
    precondition(sample.unassignedPercent == 12 && sample.charged == 52.2)
    print("PASS non-overlapping CPU shares sum to the displayed total and legacy reports still load")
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
