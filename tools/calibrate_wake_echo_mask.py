"""Fit BigSmart's two-microphone residual mask locally, using NumPy.

No wake words or recognizer scores enter this fit. The clean input is neutral
speech, and the interference recordings are speaker-only four-slot TDM reads.
See docs/voice-wake-evaluation.md for the calibration layout and held-out tests.
"""

import argparse
import os
import wave
from pathlib import Path

os.environ["OPENBLAS_NUM_THREADS"] = "1"
import numpy as np  # noqa: E402
from numpy.lib.stride_tricks import sliding_window_view as sw  # noqa: E402

SAMPLE_RATE = 16000


def read(path):
    with wave.open(str(path), "rb") as f:
        if (f.getframerate(), f.getsampwidth(), f.getnchannels()) != (
            SAMPLE_RATE,
            2,
            1,
        ):
            raise ValueError(f"Expected 16 kHz mono PCM16 in {path}")
        samples = np.frombuffer(f.readframes(f.getnframes()), "<i2").astype(float)
        if not len(samples):
            raise ValueError(f"Empty calibration source: {path}")
        return samples


def sources(root, name):
    channels = [read(root / name / f"ch{i}.wav") for i in (0, 1, 2)]
    if len(set(map(len, channels))) != 1:
        raise ValueError(f"Channel lengths differ in {name}")
    if len(channels[0]) < SAMPLE_RATE:
        raise ValueError(f"Need at least one second of each channel in {name}")
    return channels


def spec(x, win):
    a = np.sin(np.pi * (np.arange(win) + 0.5) / win)
    return np.fft.rfft(sw(np.pad(x, (win // 2, win)), win)[:: win // 2] * a, axis=-1)


def cancel(mic, reference):
    """Full-rate reference for the device's half-rate normalized LMS stage."""
    taps = 152
    x = sw(np.pad(reference, (taps - 1, 0)), taps)
    path = np.zeros(taps)
    step = 0.15 / (np.square(x).sum(axis=1) + 500.0**2 * taps)
    err = np.zeros(len(mic))
    for i in range(len(mic)):
        e = mic[i] - x[i] @ path
        path += x[i] * (e * step[i])
        if i % 256 == 0 and path @ path > 25:
            path *= 0.8
        err[i] = e
    return err


def slide(x, n):
    z = np.zeros_like(x)
    if n > 0:
        z[n:] = x[:-n]
    elif n < 0:
        z[:n] = x[-n:]
    else:
        z[:] = x
    return z


def smooth(X, al=0.6):
    c = np.zeros_like(X)
    for i in range(len(X)):
        c[i] = al * c[i - 1] + (1 - al) * X[i]
    return c


def nearby(x, shift=1):
    a = np.pad(x, ((0, 0), (shift, shift)), mode="edge")
    return 0.5 * (a[:, : -2 * shift] + a[:, 2 * shift :])


def features(v, r, win=256, look=2):
    X = spec(v, win)
    p = abs(X) ** 2
    env = np.mean(sw(np.pad(r, (win // 2, win)), win)[:: win // 2] ** 2, axis=1)
    rb = smooth(env, 0.35)
    ev = 0
    co = 0.0
    spectra = np.zeros_like(p)
    pred = np.zeros_like(p)
    for i, z in enumerate(p):
        co = 1 + co * 0.98
        ev += (rb[i] - ev) / co
        bias = np.clip((rb[i] + 2500) / (ev + 2500), 0.04, 4)
        old = spectra[i - 1]
        lo = win * 49
        pred[i] = old * bias + lo
        spectra[i] = (
            old + ((np.minimum(z, 3.0 * (old + pred[i])) if i > 10 else z) - old) / co
        )
    u = p / (pred + 0.1)
    a = np.log2(1 + u)
    u2 = smooth(u, 0.65)
    b = np.log2(1 + u2)
    c = smooth(b, 0.8)
    top = np.partition(b[:, 3 : win // 5], -3, axis=1)[:, -3:].mean(axis=1)
    f = np.arange(X.shape[1]) * SAMPLE_RATE / win

    def cols(x):
        return np.broadcast_to(x[:, None], a.shape)

    corr = np.stack(
        [
            a,
            b,
            c,
            slide(b, 2),
            nearby(b),
            nearby(b, 2),
            nearby(b, 4),
            np.log2(1 + p / (100**2 * win)) * 0.35,
            np.log2(1 + pred / (100**2 * win)) * 0.35,
            np.log2(1 + spectra / (100**2 * win)) * 0.35,
            cols(top),
            cols(smooth(top)),
            cols(b[:, 3 : win // 5].mean(axis=1)),
            cols(np.log2(1 + rb / (1000**2))),
            np.broadcast_to(np.log2(1 + f / 450), a.shape),
        ],
        axis=-1,
    )
    if look > 0:
        corr = np.concatenate(
            [
                corr,
                np.stack(
                    [
                        slide(b, -look),
                        slide(a, -look),
                        slide(nearby(b), -look),
                        cols(slide(top, -look)),
                    ],
                    axis=-1,
                ),
            ],
            axis=-1,
        )
    corr = np.minimum(9.0, corr)
    return corr, X


def infer(net, F):
    mu, sd, w, a, v, b, o, d = net
    z = np.maximum(0.0, ((F - mu) / sd) @ w + a)
    u = np.maximum(0.0, z @ v + b)
    return np.clip((u @ o + d).squeeze(-1), 0, 1)


def train(X, Y, C, epochs, batch=2048):
    # Adam with fixed-order initialization and minibatch permutations.
    X = X.astype("f")
    Y = Y.astype("f")
    mu = X.mean(axis=0)
    sd = np.maximum(0.15, X.std(axis=0))
    X = (X - mu) / sd
    W = np.random.randn(X.shape[1], C) * 0.25
    A = np.zeros(C)
    V = np.random.randn(C, C // 2) * 0.23
    B = np.zeros(C // 2)
    output_weights = np.random.randn(C // 2, 1) * 0.08
    D = np.array([0.25])
    params = [v.astype("f") for v in [W, A, V, B, output_weights, D]]
    m1 = [0.0] * 6
    m2 = [0.0] * 6
    step = 0
    for epoch in range(epochs):
        idx = np.random.permutation(len(X))
        losses = []
        for i in range(0, len(idx), batch):
            step += 1
            u = idx[i : i + batch]
            x = X[u]
            y = Y[u, :1]
            scale = Y[u, 1:]
            w, a, v, b, o, d = params
            z0 = x @ w + a
            z = np.maximum(z0, 0)
            h0 = z @ v + b
            h = np.maximum(h0, 0)
            p = h @ o + d
            e = p - y
            losses.append(np.mean(scale * e**2))
            g = e * scale / len(u)
            gh = (g @ o.T) * (h0 > 0)
            gz = (gh @ v.T) * (z0 > 0)
            grads = [
                x.T @ gz,
                gz.sum(axis=0),
                z.T @ gh,
                gh.sum(axis=0),
                h.T @ g,
                g.sum(axis=0),
            ]
            lr = 0.004 * min(step / 110, 1) * (0.25 if epoch >= epochs * 0.75 else 1)
            for j, t in enumerate(grads):
                m1[j] = m1[j] * 0.9 + 0.1 * t
                m2[j] = m2[j] * 0.995 + 0.005 * (t**2)
                params[j] -= lr * m1[j] / (np.sqrt(m2[j]) + 1e-6)
        print(f"epoch {epoch + 1}/{epochs} loss {np.mean(losses):.6f}", flush=True)
    return [mu, sd] + params


def synth(s):
    # random smooth channel response and short reflections
    rng = np.random
    sec = rng.uniform(0.02, 0.08)
    ir = np.zeros(1600)
    ir[0] = 1
    ix = rng.randint(2, 1490, size=70)
    ir[ix] = rng.randn(len(ix)) * np.exp(-ix / (sec * SAMPLE_RATE)) * 0.35
    P = np.arange(len(ir) // 2 + 1) * SAMPLE_RATE / len(ir)
    slope = np.interp(
        P, [0, 200, 700, 1500, 2300, 4000, 7900], [-12, -5, 3, 4, -2, -5, -8]
    )
    slope += np.interp(P, np.linspace(0, 8000, 30), rng.randn(30) * 4)
    ir = np.fft.irfft(np.fft.rfft(ir) * 10.0 ** (slope / 20))
    r = np.convolve(s, ir)[: len(s)]
    return np.roll(r, 200)


def feature_pair(v, w, r, win=256):
    """Use residual coherence to separate speaker distortion from near speech."""
    F, X = features(v, r, win)
    G, Z = features(w, r, win)
    count = len(X)
    p = abs(X) ** 2
    q = abs(Z) ** 2
    c = X * Z.conj()

    mu = 0.0
    sx = 0.0
    sy = 0.0
    sc = 0.0
    res = 0.0
    noise = 0.0
    b = 0.0
    s = 0.0
    P = np.zeros_like(F[:, :, :8])
    R = np.mean(sw(np.pad(r, (win // 2, win)), win)[:: win // 2] ** 2, axis=1)
    for i in range(count):
        mu = 1 + mu * 0.98
        b = 0.3 * b + 0.7 * R[i]
        s += 1 / mu * (b - s)
        rate = np.clip(b / (s + 1.0), 0.04, 6.0)
        f = 0.5 * (rate**0.45 + 0.6) / mu
        if i >= 8:
            f = f * np.clip(
                4 * (sx + sy + win * 200) * max(0.25, rate) / (p[i] + q[i] + 1.0),
                0.005,
                1.0,
            )
        sx += f * (p[i] - sx)
        sy += f * (q[i] - sy)
        sc += f * (c[i] - sc)
        eps = (sx + sy) * 0.02 + 150 * win
        tr = sc / (sy + eps)
        tr2 = sc.conj() / (sx + eps)
        noise = np.maximum(0.0, sx - abs(sc) ** 2 / (sy + eps))
        residual = abs(X[i] - Z[i] * tr) ** 2
        res = 0.5 * res + 0.5 * residual / (noise * rate + win * 49)
        resid2 = abs(Z[i] - X[i] * tr2) ** 2
        msc = abs(sc) ** 2 / ((sx + eps) * (sy + eps))
        new = resid2 / (
            np.maximum(sy - abs(sc) ** 2 / (sx + eps), 0.0) * rate + win * 49
        )
        P[i, :, 0] = np.log2(1 + res)
        P[i, :, 1] = np.log2(1 + new)
        P[i, :, 2] = msc
        P[i, :, 3] = np.clip(
            2
            * (c[i] * sc.conj()).real
            / np.sqrt((p[i] + eps) * (q[i] + eps) * (sx + eps) * (sy + eps)),
            -2,
            2,
        )
        P[i, :, 4] = np.log2(1 + (residual + resid2) / (p[i] + q[i] + win * 100))
        P[i, :, 5] = np.log2(1 + (sx + sy) / (win * 40**2))
        P[i, :, 6] = np.log2(1 + abs(tr) ** 2)
        P[i, :, 7] = np.log2(1 + abs(tr2) ** 2)

    # Frequency-local and contextual echo features
    excess = 0.5 * (F[:, :, 1] + G[:, :, 1])
    past = smooth(excess, 0.8)
    future = slide(past, -3)
    t = np.partition(excess[:, 4 : win // 5], -4, axis=1)[:, -4:].mean(axis=1)
    avg = np.partition(past[:, 4 : win // 5], -4, axis=1)[:, -4:].mean(axis=1)
    extra = np.stack(
        [
            future,
            slide(excess, -2),
            np.broadcast_to(t[:, None], excess.shape),
            np.broadcast_to(avg[:, None], excess.shape),
            nearby(excess),
            nearby(excess, 2),
        ],
        axis=-1,
    )
    return np.minimum(
        9.0, np.concatenate([F, G[:, :, [0, 1, 2, 4, 7, 8, 15, 16]], P, extra], axis=2)
    ), X


def teacher_data(root, reps=72, win=256):
    """A known clean mixture gives a target speech-to-total power ratio per bin."""
    noise = [sources(root, s) for s in ["noise80", "noise100", "echoonly"]]
    files = sorted((root / "neutrals").glob("*.wav"))
    samples = []
    labels = []
    for i in range(reps):
        m, r, n = noise[i % 3]
        off = np.random.randint(0, len(m))
        r = np.roll(r, off)
        level = np.random.uniform(0.3, 1.1)
        v = read(files[i % len(files)])
        pos = np.argmax(abs(v) > 350)
        v = np.pad(v[max(0, pos - 500) :], (np.random.randint(2200, 12000), len(m)))[
            : len(m)
        ]
        rms = 10 ** np.random.uniform(2.1, 3.35)
        if i % 14 == 0:
            rms = 0.1
        synth(v)  # Retain the reference-channel draw of the original calibration.
        filt = []
        units = []
        for x in (m, n):
            voice = np.roll(synth(v), np.random.randint(-4, 4)) * np.random.choice(
                [-1, 1]
            )
            voice = voice * rms * np.random.uniform(0.75, 1.3) / (np.std(voice) + 1.0)
            clean = np.clip(voice, -32767, 32767)
            y = cancel(np.clip(np.roll(x, off) * level + clean, -32767, 32767), r)
            filt.append(y)
            units.append(clean)
        if i % 2:
            filt = filt[::-1]
            units = units[::-1]
        F, X = feature_pair(*filt, r, win)
        S = spec(units[0], win)
        R = abs(S) ** 2 / (abs(S) ** 2 + abs(X - S) ** 2 + win * 24)
        scale = (
            0.03
            + np.clip((abs(S) / (35 * np.sqrt(win))) ** 0.8, 0, 10) * 0.6
            + np.clip((abs(X) / (30 * np.sqrt(win))) ** 0.78, 0, 14) * 0.5
        )
        Y = np.stack([R, scale], axis=-1)
        samples.append(F.reshape(-1, F.shape[-1]).astype("f"))
        labels.append(Y.reshape(-1, 2).astype("f"))
    return np.concatenate(samples), np.concatenate(labels)


def compact(F, G):
    # Average the two microphone orderings to make the mask independent of selection.
    indices = [0, 1, 2, 4, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 35, 27, 28, 29, 30]
    return np.stack([0.5 * (F[:, :, j] + G[:, :, j]) for j in indices], axis=2)


def student_data(root, net, n=40):
    """Distill the two directional predictions into one symmetric, 20-feature mask."""
    noise = [sources(root, s) for s in ["noise80", "noise100", "echoonly"]]
    files = sorted((root / "neutrals").glob("*.wav"))
    samples = []
    labels = []
    for i in range(n):
        m, r, y = noise[i % 3]
        off = np.random.randint(0, len(m))
        r = np.roll(r, off)
        level = np.random.uniform(0.5, 1.15)
        v = read(files[i % len(files)])
        pos = np.argmax(abs(v) > 350)
        v = np.pad(v[max(0, pos - 500) :], (np.random.randint(1500, 10000), len(m)))[
            : len(m)
        ]
        rms = 10 ** np.random.uniform(2.0, 3.15)
        if i % 11 == 0:
            rms = 0.1
        filt = []
        for x in (m, y):
            voice = np.roll(synth(v), np.random.randint(-4, 4)) * np.random.choice(
                [-1, 1]
            )
            voice = voice * rms * np.random.uniform(0.7, 1.4) / (np.std(voice) + 1.0)
            clean = np.clip(voice, -32767, 32767)
            z = cancel(np.clip(np.roll(x, off) * level + clean, -32767, 32767), r)
            filt.append(z)
        F, X = feature_pair(filt[0], filt[1], r)
        G, Z = feature_pair(filt[1], filt[0], r)
        M = np.sqrt(infer(net, F) * infer(net, G))
        scale = (
            0.2
            + np.minimum(8, ((abs(X) + abs(Z)) / (120 * np.sqrt(256))) ** 0.75)
            + np.sqrt(M)
        )
        labels.append(np.stack([M, scale], axis=-1).reshape(-1, 2).astype("f"))
        samples.append(compact(F, G).reshape(-1, 20).astype("f"))
    return np.concatenate(samples), np.concatenate(labels)


def emit(net, out_path):
    mu, sd, w, a, v, b, o, c = [t.astype(float) for t in net]
    w = w / sd[:, None]
    a = a - mu @ w

    def num(x):
        return f"{x:.8e}f"

    def arr(label, values):
        shape = "".join(f"[{s}]" for s in values.shape)

        def line(x):
            return ", ".join(num(t) for t in x)

        if values.ndim == 1:
            rows = [line(values[i : i + 6]) for i in range(0, len(values), 6)]
        else:
            rows = [
                "{\n        "
                + ",\n        ".join(line(x[i : i + 5]) for i in range(0, len(x), 5))
                + "}"
                for x in values
            ]
        return (
            f"inline constexpr float {label}{shape} = {{\n    "
            + ",\n    ".join(rows)
            + "\n};\n"
        )

    result = """#pragma once

#include <algorithm>
#include <cstddef>

namespace rodakos::wake_echo_mask {

// Generated by tools/calibrate_wake_echo_mask.py. The first layer includes input normalization.
"""
    result += (
        arr("kInput", w.T)
        + arr("kFirstBias", a)
        + arr("kHidden", v.T)
        + arr("kSecondBias", b)
        + arr("kOutput", o[:, 0])
        + "inline constexpr float kBias = "
        + num(c[0])
        + ";\n"
    )
    result += """
template<size_t N>
inline float Affine(const float (&row)[N], const float (&x)[N], float b) {
    for (size_t i = 0; i < N; ++i) b += row[i] * x[i];
    return b;
}

inline float Predict(const float (&x)[20]) {
    float hidden[12], out[6];
    for (size_t i = 0; i < 12; ++i) {
        hidden[i] = std::max(0.f, Affine(kInput[i], x, kFirstBias[i]));
    }
    for (size_t i = 0; i < 6; ++i) {
        out[i] = std::max(0.f, Affine(kHidden[i], hidden, kSecondBias[i]));
    }
    return std::clamp(Affine(kOutput, out, kBias), .01f, 1.f);
}

}  // namespace rodakos::wake_echo_mask
"""
    out_path.write_text(result, encoding="utf-8")


def emit_onset_transfer(root, output):
    """Calibrate only the loudspeaker component at the 18 dB protection step."""
    mic1, _, mic2 = sources(root.parent, root.name)

    def spectrum(x):
        # Match the four cascaded moving averages and the fourth sample phase.
        for _ in range(4):
            x = np.convolve(x, np.full(4, 0.25))[: len(x)]
        frames = sw(np.pad(x[3::4], (96, 0)), 128)[::32]
        return np.fft.rfft(frames * np.hanning(128), axis=1)[:, 4:25]

    first, second = map(spectrum, (mic1, mic2))
    if min(mic1.std(), mic2.std()) < 1:
        raise ValueError("Both microphones must contain speaker audio")
    transfer = (first * second.conj()).mean(axis=0) / (
        np.mean(abs(second) ** 2, axis=0) + 20 * 128
    )
    residual = np.mean(abs(first - second * transfer) ** 2, axis=0) + 40 * 32
    lines = [
        "#pragma once",
        "",
        "namespace rodakos::wake_echo_transfer {",
        "// Normalized BigSmart speaker-only TDM calibration at 18/0 dB.",
        "struct Band { float re, im, inverse_power; };",
        "inline constexpr Band kBands[] = {",
    ]
    for h, noise in zip(transfer, residual):
        lines.append(f"    {{{h.real:.8e}f, {h.imag:.8e}f, {1 / noise:.8e}f}},")
    lines.extend(["};", "}  // namespace rodakos::wake_echo_transfer", ""])
    output.write_text("\n".join(lines), encoding="utf-8", newline="\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "root",
        type=Path,
        help="mask calibration root, or the speaker-only channel directory for --onset",
    )
    parser.add_argument(
        "output", type=Path, help="new header for the mask or onset transfer"
    )
    parser.add_argument(
        "--onset", action="store_true", help="fit the diagnostic speech onset transfer"
    )
    args = parser.parse_args()
    if args.output.exists():
        parser.error("choose a new output path to keep the existing calibration")
    if args.onset:
        emit_onset_transfer(args.root, args.output)
        return
    if len(list((args.root / "neutrals").glob("*.wav"))) < 24:
        parser.error("At least 24 neutral speech WAVs are required")
    np.random.seed(780)
    X, Y = teacher_data(args.root)
    teacher = train(X, Y, 24, epochs=18)
    del X, Y
    np.random.seed(859)
    X, Y = student_data(args.root, teacher)
    # Reproduce the RNG position after the first 16-feature sizing run.
    for shape in [(16, 12), (12, 6), (6, 1)]:
        np.random.randn(*shape)
    for _ in range(16):
        np.random.permutation(len(X))
    student = train(X, Y, 12, epochs=16)
    emit(student, args.output)


if __name__ == "__main__":
    main()
