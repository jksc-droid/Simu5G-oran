# Modified Simu5G: O-RAN Near-RT RIC integration

Modified version of [Simu5G](https://github.com/Unipisa/Simu5G) v1.6.0, developed for a master's project. The simulated gNB connects to a real Near-RT RIC over the E2 interface, and an xApp can control the resource blocks (RBs) of each data radio bearer (DRB).

This is not the official distribution. Only the changes from the original are listed below.

## What was added

- **E2 agent (`E2AgentApp`)**: connects the gNB to the RIC, sends metrics (E2SM-KPM) and receives control commands (E2SM-RC).
- **`RIC_MANAGED` scheduler**: applies the minimum, maximum and dedicated RB limits set by the RIC for each DRB. It can run on top of quotas or of Simu5G's Proportional Fair (`ricSharingMode`).
- **Per-DRB metrics**: delay, late packets, queue, RB usage, channel quality and throughput, with GBR and non-GBR traffic separated.
- **`RicPolicySweepApp`**: tests RB policies without the RIC and writes the metrics to CSV.
- **Project scenarios**: in `simulations/nr/e2demo/`.

## What was fixed

- **Uplink QFI**: it was always 0, because the DSCP did not reach the SDAP layer.
- **RB usage**: it was always reported as 0, due to a calculation error.
- **Downlink queue**: a connection could stop being served while it still had queued data.
- **Packet counting (`PacketFlowObserver`)**: there was a memory leak, and some uplink packets were not counted.
- **DRR scheduler**: each UE was limited to 160 bytes per TTI, even when the cell was idle.

## Where the changes are

| Path | Content |
|---|---|
| `src/simu5g/apps/e2agent/` | E2 agent and policy testing |
| `src/simu5g/stack/mac/` | scheduler and RB policies |
| `src/simu5g/corenetwork/statsCollector/` | metrics |
| `src/simu5g/stack/` (`packetFlowObserver`, `rlc`, `sdap`, `ip2nic`) | fixes and measurements |
| `src/makefrag` | linking with the E2 library |

## Additional dependencies

- `libsctp` and [`sim-e2-interface`](https://github.com/jksc-droid/sim-e2-interface-oran), required to build;
- [`oran-sc-ric`](https://github.com/jksc-droid/oran-sc-ric-simu5g), only needed to use the RIC.

Setup: [E2 and RIC guide](doc/E2_RIC_CONFIGURATION_GUIDE.md).

## License and credits

Simu5G is developed by the University of Pisa and distributed under the LGPL; see [`LICENSE.md`](LICENSE.md) and the [official website](http://simu5g.org). The original authors are not responsible for the modifications in this repository.
