# DevQ

Keep your Mac responsive while coding agents run builds and tests. DevQ queues heavy jobs when your Mac is under pressure and resumes them automatically.

## Install

Requires an Apple silicon Mac, macOS 13 or later, and Xcode Command Line Tools.

```sh
git clone https://github.com/snowdamiz/devq.git
cd devq
sh install.sh
sh menu/install.sh
```

DevQ starts at login. Click **Q** in the menu bar to see what’s running. Drag the top of the panel to keep it floating above your work.

- **Jobs** groups automated browsers with their helpers. **Other** shows busy apps and services.
- **Waiting** shows why a job paused and how long it’s been waiting.
- Click **Automatic** and choose **Manual** to set your own limits.
- Optional [Jev roles](docs/README.md#jev-roles) sends process names and launch context to TypeSafe to classify work across your account. DevQ controls scheduling locally.

<p align="center">
  <img src="docs/menu.png" width="270" alt="DevQ showing Mac CPU usage and three jobs with sample data">
  &nbsp;
  <img src="docs/tuning.png" width="270" alt="Manual controls for load, swap, memory reserve and wake delay">
</p>

[Set up agent notifications](docs/README.md#agent-awareness) · [Terminal commands](docs/README.md#terminal-commands) · [Full guide](docs/README.md)
