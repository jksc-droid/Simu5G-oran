#!/usr/bin/env python3
"""Serve a PPO RRM DL policy (ppo_rrm_dl.onnx or ppo_rrm_dl_qos.onnx) to RicPolicySweepApp (mode = "policy").

Usage: .venv/bin/python serve_policy.py [--port 5555] [--model ppo_rrm_dl.onnx] [--preproc preproc.json]
                                        [--log decisions.csv]
       QoS model: --model ppo_rrm_dl_qos.onnx --preproc preproc_qos.json
Needs numpy and onnxruntime (see README.md: `python3 -m venv .venv && .venv/bin/pip install numpy onnxruntime`).

Line-based TCP protocol (each simulation run opens its own connection; clients served in threads):
    client: HELLO <static cols>;<measured cols>  names/order of the values the client sends
    server: OK                                    (or ERR <reason> and close, if the model needs a missing one)
    client: REG ue,drb,<static values>            once per DRB (QoS profile: does not change)
    client: OBS <t> <n>                           then n lines "ue,drb,<measured values>" ("nan" allowed)
    server: n lines "ue,drb,max,min,dedicated"    DL per mille, normalized (dedicated <= min <= max)
    client: BYE
The model's inputs (preproc obs_cols) are built by name from the static and measured values plus the policy
in force during the period (dl_{max,min,dedicated}_permille), which is this server's own previous decision
for that DRB ("no policy" 1000,0,0 before the first). With preproc feature_set "qos_v1" the derived QoS/RB
features are computed here, exactly as qos_features() in PPO_rrm_dl_qos.py; DRBs whose PDB is in
excluded_pdb_ms get no policy (the model was not trained on them). Feature set "qos_v2" (PPO_rrm_dl_v5.py, cell
environment) adds cell_min_permille: the sum of the mins in force for all DRBs of the OBS (one OBS = one cell,
one period), i.e. of this server's previous decisions; its excluded_pdb_ms is empty. Then the training preprocessing (NaN -> 0,
log1p, (x - mean) / scale), the model, and the argmax of each action head.

Cell-level guard (off by default, see doc/fixes/2026-09-29-work-conserving-dataset-v4.md section 12.3): the model
decides each DRB alone and can reserve more than the cell has (sum of mins of 2.4x the cell at 140% load), which
turns the guarantees into a priority queue and starves DRBs without a min. With --excluded-policy MAX,MIN,DED the
excluded DRBs get that policy instead of "no policy"; with --min-budget B (per mille of the cell), when the mins
of one OBS (= one cell, one period) add up to more than B, the mins and dedicated shares of the model-driven DRBs
are scaled down by the same factor (rounded down) so that the total, excluded DRBs included, fits in B; the
model's ranking between DRBs is kept and the rest of the cell stays for the proportional pass.
"""
import argparse
import json
import os
import socketserver
import sys
import threading

import numpy as np
import onnxruntime as ort

HERE = os.path.dirname(os.path.abspath(__file__))
HEADS = ["dl_max_permille", "dl_min_permille", "dl_dedicated_permille"]
NO_POLICY = (1000, 0, 0)
# Raw values each feature set needs from the client (static from REG + measured from OBS)
QOS_RAW = ["priority", "gbr", "delay_budget_ms", "offered_Bps",
           "dl_delay_ms", "dl_buffer_bytes", "dl_bytes_per_prb", "dl_prbs", "cell_dl_prbs"]


class Policy:
    def __init__(self, model, preproc):
        with open(preproc) as f:
            p = json.load(f)
        self.cols = p["obs_cols"]
        self.qos = p.get("feature_set") in ("qos_v1", "qos_v2")
        # qos_v2 (PPO_rrm_dl_v5): + cell_min_permille, the sum of the mins in force in the cell (this OBS)
        self.cell_feat = p.get("feature_set") == "qos_v2"
        if self.qos:
            self.cell_prb_per_s = float(p["cell_prb_per_s"])
            self.bpp_default = float(p["bpp_default"])
            self.excluded_pdb = set(float(v) for v in p["excluded_pdb_ms"])
            self.needs = QOS_RAW
        else:
            self.needs = [c for c in self.cols if c not in HEADS]
        self.log_idx = [self.cols.index(c) for c in p["log1p_cols"]]
        self.mean = np.asarray(p["mean"], dtype=np.float64)
        self.scale = np.asarray(p["scale"], dtype=np.float64)
        self.nan_to = float(p["nan_to"])
        self.levels = [np.asarray(p["action_heads"][h]) for h in HEADS]
        self.splits = np.cumsum([len(lv) for lv in self.levels])[:-1]
        opts = ort.SessionOptions()
        opts.intra_op_num_threads = 1
        opts.inter_op_num_threads = 1
        self.sess = ort.InferenceSession(model, opts, providers=["CPUExecutionProvider"])
        self.lock = threading.Lock()

    def features(self, v, last_bpp):
        """Raw values of one DRB (dict name -> value) -> dict of the model's features (policy excluded).
        last_bpp: dict holding this DRB's last bytes-per-PRB, updated here (qos_v1 only)."""
        if not self.qos:
            return {c: v[c] for c in self.needs}
        bpp = v["dl_bytes_per_prb"]
        if np.isnan(bpp):
            bpp = last_bpp.get("v", self.bpp_default)
        last_bpp["v"] = bpp
        bpp = max(bpp, 1.0)
        delay = 0.0 if np.isnan(v["dl_delay_ms"]) else v["dl_delay_ms"]
        pdb = v["delay_budget_ms"]
        return {"gbr": v["gbr"], "priority": v["priority"], "pdb_ms": pdb,
                "delay_ratio": delay / pdb,
                "backlog_prb_permille": v["dl_buffer_bytes"] / bpp / self.cell_prb_per_s * 1000,
                "demand_prb_permille": v["offered_Bps"] / bpp / self.cell_prb_per_s * 1000,
                "used_prb_permille": v["dl_prbs"] / self.cell_prb_per_s * 1000,
                "cell_util": v["cell_dl_prbs"] / self.cell_prb_per_s}

    def excluded(self, v):
        return self.qos and float(v["delay_budget_ms"]) in self.excluded_pdb

    def guard(self, act, skip, budget, excluded_policy):
        """Cell-level guard on one OBS: act int [N, 3] (max, min, dedicated), skip bool [N] (excluded DRBs)."""
        if excluded_policy is not None:
            act[skip] = excluded_policy
        if budget is None:
            return act
        total = act[:, 1].sum()
        if total <= budget:
            return act
        fixed = act[skip, 1].sum()
        model = act[~skip, 1].sum()
        f = max(budget - fixed, 0) / model if model > 0 else 0.0
        act[~skip, 1] = np.floor(act[~skip, 1] * f)
        act[~skip, 2] = np.minimum(np.floor(act[~skip, 2] * f), act[~skip, 1])
        return act

    def act(self, raw):
        """raw [N, len(cols)] -> int [N, 3] (max, min, dedicated) per mille, normalized like RrmPolicy::Ratios."""
        x = np.nan_to_num(raw.astype(np.float64), nan=self.nan_to)
        x[:, self.log_idx] = np.log1p(np.maximum(x[:, self.log_idx], 0.0))
        x = ((x - self.mean) / self.scale).astype(np.float32)
        with self.lock:
            logits = self.sess.run(["logits"], {"obs": x})[0]
        idx = [h.argmax(axis=1) for h in np.split(logits, self.splits, axis=1)]
        mx, mn, dd = (lv[i] for lv, i in zip(self.levels, idx))
        mn = np.minimum(mn, mx)
        dd = np.minimum(dd, mn)
        return np.stack([mx, mn, dd], axis=1)


class Handler(socketserver.StreamRequestHandler):
    def reply(self, text):
        self.wfile.write(text.encode())
        self.wfile.flush()

    def handle(self):
        srv = self.server
        pol = srv.policy
        peer = f"{self.client_address[0]}:{self.client_address[1]}"
        hello = self.rfile.readline().decode().split()
        if len(hello) != 2 or hello[0] != "HELLO" or ";" not in hello[1]:
            self.reply("ERR expected HELLO <static cols>;<measured cols>\n")
            print(f"[{peer}] rejected: {' '.join(hello)}", file=sys.stderr)
            return
        static_cols, measured_cols = (part.split(",") for part in hello[1].split(";"))
        missing = [c for c in pol.needs if c not in static_cols + measured_cols]
        if missing:
            self.reply(f"ERR model needs {','.join(missing)}\n")
            print(f"[{peer}] rejected, missing {missing}", file=sys.stderr)
            return
        self.reply("OK\n")
        print(f"[{peer}] connected", file=sys.stderr)
        static, prev, last_bpp = {}, {}, {}  # per (ue, drb): QoS profile, policy in force, last bytes/PRB
        n_req = 0
        while True:
            line = self.rfile.readline().decode().strip()
            if not line or line == "BYE":
                break
            cmd, _, rest = line.partition(" ")
            if cmd == "REG":
                f = rest.split(",")
                static[(f[0], f[1])] = dict(zip(static_cols, (float(x) for x in f[2:])))
                continue
            if cmd != "OBS":
                self.reply(f"ERR unknown command {cmd}\n")
                return
            t, n = rest.split()
            ids, raw, skip = [], [], []
            for _ in range(int(n)):
                f = self.rfile.readline().decode().strip().split(",")
                key = (f[0], f[1])
                if key not in static:
                    self.reply(f"ERR ue {f[0]} drb {f[1]} not registered\n")
                    return
                v = dict(static[key])
                v.update(zip(measured_cols, (float(x) for x in f[2:])))
                feat = pol.features(v, last_bpp.setdefault(key, {}))
                feat.update(zip(HEADS, prev.get(key, NO_POLICY)))
                if pol.cell_feat:
                    feat["cell_min_permille"] = 0.0   # filled below, once the whole cell is known
                ids.append(key)
                raw.append([feat[c] for c in pol.cols])
                skip.append(pol.excluded(v))
            raw = np.asarray(raw, dtype=np.float64).reshape(len(raw), len(pol.cols))
            if pol.cell_feat:
                raw[:, pol.cols.index("cell_min_permille")] = sum(prev.get(k, NO_POLICY)[1] for k in ids)
            act = pol.act(raw)
            skip = np.asarray(skip, dtype=bool)
            act[skip] = NO_POLICY
            act = pol.guard(act, skip, srv.min_budget, srv.excluded_policy)
            for i, key in enumerate(ids):
                prev[key] = tuple(int(x) for x in act[i])
            self.reply("".join(f"{u},{d},{a[0]},{a[1]},{a[2]}\n" for (u, d), a in zip(ids, act)))
            if srv.log is not None:
                with srv.log_lock:
                    for (u, d), r, a in zip(ids, raw, act):
                        srv.log.write(f"{peer},{t},{u},{d}," + ",".join(f"{x:g}" for x in r)
                                      + f",{a[0]},{a[1]},{a[2]}\n")
            n_req += 1
        print(f"[{peer}] closed after {n_req} requests", file=sys.stderr)


class Server(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=5555)
    ap.add_argument("--model", default=os.path.join(HERE, "ppo_rrm_dl.onnx"))
    ap.add_argument("--preproc", default=os.path.join(HERE, "preproc.json"))
    ap.add_argument("--min-budget", type=int, metavar="B",
                    help="cap the sum of the DL mins of a cell at B per mille (scales the model's mins down)")
    ap.add_argument("--excluded-policy", metavar="MAX,MIN,DED",
                    help="policy for DRBs in excluded_pdb_ms instead of no policy (1000,0,0), e.g. 1000,20,10")
    ap.add_argument("--log", help="CSV with every decision (peer,t,ue,drb,<raw obs>,max,min,dedicated)")
    args = ap.parse_args()

    srv = Server((args.host, args.port), Handler)
    srv.policy = Policy(args.model, args.preproc)
    srv.min_budget = args.min_budget
    srv.excluded_policy = None
    if args.excluded_policy:
        mx, mn, dd = (int(x) for x in args.excluded_policy.split(","))
        mn = min(mn, mx)
        srv.excluded_policy = (mx, mn, min(dd, mn))
    srv.log_lock = threading.Lock()
    srv.log = None
    if args.log:
        srv.log = open(args.log, "w", buffering=1)
        srv.log.write("peer,t,ue,drb," + ",".join(srv.policy.cols) + "," + ",".join("a_" + h for h in HEADS) + "\n")
    print(f"serving {args.model} on {args.host}:{args.port} (min budget {srv.min_budget}, "
          f"excluded policy {srv.excluded_policy or NO_POLICY})", file=sys.stderr)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        if srv.log:
            srv.log.close()


if __name__ == "__main__":
    main()
