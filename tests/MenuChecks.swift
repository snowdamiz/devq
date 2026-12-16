import Foundation

@main struct Checks {
  static func main() throws {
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
    precondition(s.running.count == 1 && s.others.count == 1 && s.waiting.count == 1)
    precondition(
      s.waiting[0].name == "Example worker" && s.waiting[0].detail.contains("memory budget"))
    precondition(!Snapshot("offline").online)
    let original = Data("load 22 30\nswap 5 37\ncache 300\nwake 4.5\nsafety 240\nnice 10\n".utf8)
    var fields = Limits(original)!
    precondition(fields.valid)
    fields.numbers[0] = 31
    precondition(!fields.valid)
    print("PASS menu status, queue reasons, worker categories, offline state and thresholds")
  }
}
