# kvm-runner-check

Checks what nested KVM on a GitHub-hosted runner can do, first with a small KVM program and then with a real
[virtax](https://github.com/boxd-sh/virtax) machine. It is an experiment: results are in the Actions tab.

- `raw/two_cpus.c`: a two-processor KVM guest with no virtax. One processor is stopped at an instruction 500 times
  while the other runs on.
- `monitor/`: a small change to virtax 0.1.26's machine monitor, applied to its source by the workflow.
- `guest/shop.c`: a small two-thread program, run inside the machine.
- `test/virtax.sh`: installs virtax on the runner, puts the changed monitor in place and runs the program with and
  without the hold. Use a disposable host only: it changes ssh, firewall and system services.

What `monitor/` adds becomes part of virtax's monitor, which is under the
[PolyForm Noncommercial License 1.0.0](https://polyformproject.org/licenses/noncommercial/1.0.0) with virtax's Small
Company Exception. Virtax's own source is fetched, not copied here.
