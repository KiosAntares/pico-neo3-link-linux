#!/usr/bin/env python3
"""Compare the Pico HMD report's int16 block with finite differences of its own pose."""
import struct, sys, math
import numpy as np

def reports_pcap(path):
    data = open(path, 'rb').read(); off = 24
    while off + 16 <= len(data):
        ts, tus, incl, orig = struct.unpack_from('<IIII', data, off)
        rec = data[off + 16: off + 16 + incl]; off += 16 + incl
        if len(rec) < 27: continue
        hlen = struct.unpack_from('<H', rec, 0)[0]
        pay = rec[hlen:]
        if rec[21] == 0x82 and len(pay) == 64 and pay[0] == 0xAA and pay[2] == 0x01:
            yield pay

def reports_raw(path):
    d = open(path, 'rb').read()
    for i in range(0, len(d) - 63, 64):
        p = d[i:i + 64]
        if p[0] == 0xAA and p[2] == 0x01: yield p

src = sys.argv[1]
it = reports_pcap(src) if src.endswith('.pcap') else reports_raw(src)
rows = []
for p in it:
    q = struct.unpack_from('<4f', p, 3); pos = struct.unpack_from('<3f', p, 19)
    s = struct.unpack_from('>9h', p, 31)
    t = int.from_bytes(p[58:63], 'big') / 1e9
    rows.append((t, q, pos, s))
# dedupe by device time
seen = {}; 
for r in rows: seen.setdefault(r[0], r)
rows = sorted(seen.values())
t = np.array([r[0] for r in rows]); Q = np.array([r[1] for r in rows]); P = np.array([r[2] for r in rows]); S = np.array([r[3] for r in rows], float)
print(len(rows), 'HMD samples, span %.1f s, median dt %.2f ms' % (t[-1] - t[0], 1e3 * np.median(np.diff(t))))

def qmul(a, b):
    ax, ay, az, aw = a.T; bx, by, bz, bw = b.T
    return np.stack([aw*bx + ax*bw + ay*bz - az*by, aw*by - ax*bz + ay*bw + az*bx, aw*bz + ax*by - ay*bx + az*bw, aw*bw - ax*bx - ay*by - az*bz], 1)
def qinv(a): return a * np.array([-1, -1, -1, 1])
def qlog2(d):
    d = d * np.sign(d[:, 3:4] + 1e-12)
    v = d[:, :3]; n = np.linalg.norm(v, axis=1, keepdims=True); ang = 2 * np.arctan2(n, d[:, 3:4])
    return np.where(n > 1e-9, v / np.maximum(n, 1e-12) * ang, 2 * v)

k = 2  # centred difference over +-k samples
dt = (t[2*k:] - t[:-2*k])[:, None]
q0, q1 = Q[:-2*k], Q[2*k:]
w_world = qlog2(qmul(q1, qinv(q0))) / dt
w_body = qlog2(qmul(qinv(q0), q1)) / dt
v_fd = (P[2*k:] - P[:-2*k]) / dt
tc = t[k:-k]; Sc = S[k:-k]
v_fd_mid = v_fd
acc_fd = np.zeros_like(v_fd)
vv = (P[2:] - P[:-2]) / (t[2:] - t[:-2])[:, None]  # velocity at samples 1..n-2
a = (vv[2:] - vv[:-2]) / (t[3:-1] - t[1:-3])[:, None]  # accel at samples 2..n-3

def fit(name, rep, ref):
    for j in range(3):
        x, y = rep[:, j], ref[:, j]
        m = np.isfinite(x) & np.isfinite(y)
        x, y = x[m], y[m]
        if np.std(y) < 1e-9 or np.std(x) < 1e-9:
            print(f'  {name}[{j}]: flat (rep std {np.std(x):.4g}, ref std {np.std(y):.4g})'); continue
        c = np.corrcoef(x, y)[0, 1]; g = np.dot(x, y) / np.dot(x, x)
        print(f'  {name}[{j}]: corr {c:+.3f}  ref = {g:.3f} x rep   ref std {np.std(y):.4f}  rep std {np.std(x):.4f}')

print('linear velocity: int16[0..2]/1000 vs d(pos)/dt')
fit('v', Sc[:, 0:3] / 1000, v_fd)
print('angular velocity: int16[6..8]/100 vs world-frame finite difference')
fit('w_world', Sc[:, 6:9] / 100, w_world)
print('angular velocity: int16[6..8]/100 vs body-frame finite difference')
fit('w_body', Sc[:, 6:9] / 100, w_body)
print('linear acceleration: int16[3..5]/100 vs d2(pos)/dt2')
fit('a', S[2:-2, 3:6] / 100, a)
# lag search for angular velocity (world)
best = []
for lag in range(-6, 7):
    if lag >= 0: x, y = Sc[lag:, 6:9] / 100, w_world[:len(w_world) - lag]
    else: x, y = Sc[:lag, 6:9] / 100, w_world[-lag:]
    err = np.sqrt(np.mean((x - y) ** 2)); best.append((err, lag))
print('angular velocity RMS error vs sample lag (rep shifted by lag):', ' '.join(f'{l}:{e:.4f}' for e, l in sorted(best, key=lambda z: z[1])))
print('max |w| finite diff %.2f rad/s; max |w| reported %.2f rad/s' % (np.abs(w_world).max(), np.abs(Sc[:, 6:9] / 100).max()))

def rot(qs, v):  # rotate v by q (x,y,z,w)
    u = qs[:, :3]; w = qs[:, 3:4]
    t2 = 2 * np.cross(u, v)
    return v + w * t2 + np.cross(u, t2)
print('--- extra checks')
best = []
for lag in range(-4, 5):
    if lag >= 0: x, y = Sc[lag:, 6:9] / 100, w_body[:len(w_body) - lag]
    else: x, y = Sc[:lag, 6:9] / 100, w_body[-lag:]
    best.append((np.sqrt(np.mean((x - y) ** 2)), lag))
print('gyro vs body FD, RMS by lag (positive = report later):', ' '.join(f'{l}:{e:.4f}' for e, l in sorted(best, key=lambda z: z[1])))
Qc = Q[k:-k]
v_body = rot(qinv(Qc), v_fd)
print('linear velocity int16/1000 vs BODY-frame d(pos)/dt')
fit('v_body', Sc[:, 0:3] / 1000, v_body)
# velocity of a point offset r (body frame) from the tracked point: v + w x (R r)
Wworld = rot(Qc, Sc[:, 6:9] / 100)
A = []; b = []
for j in range(3):
    pass
# least squares: rep_v (world) = v_fd + w_world x (R r)  -> solve r
Mx = []; rhs = []
for i in range(len(Qc)):
    R = np.array([rot(Qc[i:i+1], np.eye(3)[c:c+1])[0] for c in range(3)]).T
    wx = np.array([[0, -Wworld[i, 2], Wworld[i, 1]], [Wworld[i, 2], 0, -Wworld[i, 0]], [-Wworld[i, 1], Wworld[i, 0], 0]])
    Mx.append(wx @ R); rhs.append(Sc[i, 0:3] / 1000 - v_fd[i])
Mx = np.concatenate(Mx); rhs = np.concatenate(rhs)
r, *_ = np.linalg.lstsq(Mx, rhs, rcond=None)
res = rhs - Mx @ r
print('lever arm fit: reported v = d(pos)/dt + w x R r, r (body, m) =', np.round(r, 4), ' residual RMS %.4f m/s vs rhs RMS %.4f' % (np.sqrt(np.mean(res**2)), np.sqrt(np.mean(rhs**2))))
