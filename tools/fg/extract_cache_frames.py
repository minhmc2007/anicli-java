#!/usr/bin/env python3
import argparse, collections, json, os, re, shutil, sqlite3, struct, subprocess, sys, tarfile, tempfile

def run(cmd, **kw):
    return subprocess.run(cmd, **kw)

def adb_resolve(serial):
    def devices():
        out = run(["adb", "devices"], capture_output=True, text=True).stdout
        devs = []
        for line in out.splitlines()[1:]:
            parts = line.split()
            if len(parts) >= 2 and parts[1] == "device":
                devs.append(parts[0])
        return devs
    devs = devices()
    if serial:
        if serial in devs:
            return serial
        # try connecting if serial looks like host:port
        if ":" in serial:
            run(["adb", "connect", serial], capture_output=True, text=True)
            if serial in devices():
                return serial
        raise RuntimeError(f"ADB device not available: {serial}")
    if len(devs) == 1:
        return devs[0]
    # Discover adbd loopback listener (environment may expose adbd over localhost only).
    try:
        ss = run(["ss", "-tlnp"], capture_output=True, text=True).stdout
    except FileNotFoundError:
        ss = ""
    ports = []
    for line in ss.splitlines():
        if "adbd" in line:
            m = re.search(r":(\d+)\s", line)
            if m:
                ports.append(int(m.group(1)))
    for port in ports:
        serial_candidate = f"127.0.0.1:{port}"
        run(["adb", "connect", serial_candidate], capture_output=True, text=True)
    devs = devices()
    if len(devs) == 1:
        return devs[0]
    if len(devs) > 1:
        # Prefer device matching target model if present; else first active device.
        for d in devs:
            model = run(["adb", "-s", d, "shell", "getprop ro.product.model"], capture_output=True, text=True).stdout.strip()
            if model:
                return d
        return devs[0]
    raise RuntimeError("no ADB device connected")

def adb_shell(serial, cmd, binary=False, check=True):
    r = run(["adb", "-s", serial, "shell", cmd], capture_output=True)
    if check and r.returncode != 0:
        raise RuntimeError(f"adb shell failed ({r.returncode}): {cmd}\n{r.stderr.decode(errors='replace')}")
    return r.stdout if binary else r.stdout.decode(errors="replace")

def adb_exec_out(serial, cmd):
    return run(["adb", "-s", serial, "exec-out", cmd], capture_output=True)

def parse_meta(blob):
    meta = {}
    try:
        count = struct.unpack(">I", blob[:4])[0]
        pos = 4
        for _ in range(count):
            klen = struct.unpack(">H", blob[pos:pos+2])[0]; pos += 2
            key = blob[pos:pos+klen].decode(errors="replace"); pos += klen
            vlen = struct.unpack(">I", blob[pos:pos+4])[0]; pos += 4
            val = blob[pos:pos+vlen]; pos += vlen
            meta[key] = int.from_bytes(val, "big") if vlen <= 8 else val
    except Exception:
        pass
    return meta

def find_episodes(db_path, cache_file_names):
    con = sqlite3.connect(db_path)
    idx_tables = [r[0] for r in con.execute("select name from sqlite_master where type='table' and name like 'ExoPlayerCacheIndex%'")]
    episodes = []
    for table in idx_tables:
        suffix = table[len("ExoPlayerCacheIndex"):]
        file_table = "ExoPlayerCacheFileMetadata" + suffix
        file_meta = {}
        try:
            for name, length in con.execute(f"select name,length from {file_table}"):
                file_meta[name] = length
        except sqlite3.Error:
            continue
        groups = collections.defaultdict(list)
        for row_id, key, metadata in con.execute(f"select id,key,metadata from {table}"):
            parts = key.split("|")
            group = "|".join(parts[:3]) if len(parts) >= 3 else key
            groups[group].append((row_id, key, parse_meta(metadata or b"")))
        for group, rows in groups.items():
            segments = {}
            total = 0
            complete = True
            names = []
            for row_id, key, meta in rows:
                m = re.search(r"seg_(\d+)\.ts", key)
                if not m:
                    continue
                idx = int(m.group(1))
                if idx in segments:
                    continue
                exo_len = meta.get("exo_len")
                # Find matching cache file for this index id.
                candidates = [n for n in file_meta if n.startswith(str(row_id) + ".")]
                if not candidates:
                    complete = False
                    break
                name = candidates[0]
                if name not in cache_file_names:
                    complete = False
                    break
                if exo_len is None:
                    exo_len = file_meta.get(name, 0)
                if exo_len <= 0:
                    complete = False
                    break
                segments[idx] = (row_id, name, int(exo_len))
                names.append(name)
                total += int(exo_len)
            if not segments:
                continue
            max_idx = max(segments)
            if set(segments.keys()) != set(range(max_idx + 1)):
                complete = False
            if complete:
                ordered = [segments[i] for i in range(max_idx + 1)]
                episodes.append({
                    "group": group,
                    "suffix": suffix,
                    "total_bytes": total,
                    "segments": ordered,
                    "count": len(ordered),
                })
    con.close()
    episodes.sort(key=lambda e: e["total_bytes"])
    return episodes

def pull_episode(serial, cache_dir, episode, cache_paths, workdir):
    names = [seg[1] for seg in episode["segments"]]
    rel_paths = [cache_paths[n][len(cache_dir):].lstrip("/") if cache_paths[n].startswith(cache_dir) else cache_paths[n] for n in names]
    # Build device file list and pull via tar to minimize per-file adb overhead.
    list_path = "/data/local/tmp/anicli_fg_pull_list.txt"
    payload = "\n".join(rel_paths) + "\n"
    r = run(["adb", "-s", serial, "shell", f"cat > {list_path}"], input=payload.encode(), capture_output=True)
    tar_path = os.path.join(workdir, "episode_files.tar")
    r2 = run(["adb", "-s", serial, "exec-out", f"cd {cache_dir} && tar cf - -T {list_path}"], capture_output=True)
    extracted = {}
    if r2.returncode == 0 and len(r2.stdout) > 512:
        with open(tar_path, "wb") as f:
            f.write(r2.stdout)
        with tarfile.open(tar_path, "r:*") as tf:
            for member in tf.getmembers():
                if not member.isfile():
                    continue
                base = os.path.basename(member.name)
                if base in names and base not in extracted:
                    fobj = tf.extractfile(member)
                    if fobj is None:
                        continue
                    data = fobj.read()
                    extracted[base] = data
    if len(extracted) != len(names):
        for name in names:
            r3 = adb_exec_out(serial, f"cat {cache_paths[name]}")
            if r3.returncode != 0 or not r3.stdout:
                raise RuntimeError("failed to pull cache file " + name)
            extracted[name] = r3.stdout
    parts = []
    for _row, name, exo_len in episode["segments"]:
        data = extracted[name]
        if len(data) >= exo_len:
            parts.append(data[:exo_len])
        else:
            raise RuntimeError(f"short cached segment {name}: {len(data)} < {exo_len}")
    blob = b"".join(parts)
    # Basic MPEG-TS sync check (first bytes should contain 0x47 sync points).
    if blob.count(b"\x47", 0, min(len(blob), 4096)) < 10:
        raise RuntimeError("reconstructed episode is not MPEG-TS")
    ep_path = os.path.join(workdir, "episode.ts")
    with open(ep_path, "wb") as f:
        f.write(blob)
    return ep_path

def probe_stream(ep_path):
    r = run(["ffprobe", "-v", "error", "-select_streams", "v:0", "-show_entries",
             "stream=avg_frame_rate,r_frame_rate,width,height", "-of", "json", ep_path],
            capture_output=True, text=True)
    if r.returncode != 0:
        raise RuntimeError("ffprobe failed: " + r.stderr.strip())
    streams = json.loads(r.stdout).get("streams", [])
    if not streams:
        raise RuntimeError("ffprobe returned no video stream")
    st = streams[0]
    def frac(s):
        if "/" in s:
            a, b = s.split("/", 1)
            a, b = float(a), float(b)
            return a / b if b else 0.0
        return float(s)
    avg = frac(st.get("avg_frame_rate", "0/0"))
    rrate = frac(st.get("r_frame_rate", "0/0"))
    fps = avg if 0 < avg < 200 else rrate
    if not (0 < fps < 200):
        raise RuntimeError("invalid source frame rate")
    return fps, int(st["width"]), int(st["height"])

def decode_analysis(ep_path, workdir, max_frames=2400):
    out = os.path.join(workdir, "analysis.gray")
    cmd = ["ffmpeg", "-y", "-v", "error", "-i", ep_path, "-an", "-sn",
           "-vf", "scale=160:90,format=gray", "-frames:v", str(max_frames),
           "-fps_mode", "passthrough", "-f", "rawvideo", out]
    r = run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        raise RuntimeError("analysis decode failed: " + r.stderr.strip()[-400:])
    data = open(out, "rb").read()
    fs = 160 * 90
    n = len(data) // fs
    frames = [data[i*fs:(i+1)*fs] for i in range(n)]
    return frames

def pixel_diff(a, b):
    # fast mean absolute difference without external deps
    total = sum(abs(x - y) for x, y in zip(a, b))
    return total / (len(a) * 255.0)

def select_windows(frames, requested):
    n = len(frames)
    if n < 80:
        raise RuntimeError(f"decoded only {n} analysis frames; episode too short")
    diffs = [0.0] * n
    for i in range(1, n):
        diffs[i] = pixel_diff(frames[i - 1], frames[i])
    # Cut boundaries: frame i-1 -> i with strong rise and local dominance.
    candidates = []
    for i in range(2, n - 2):
        d = diffs[i]
        local_prev = max(diffs[max(1, i - 2):i])
        local_next = max(diffs[i + 1:min(n, i + 3)])
        if d >= 0.085 and d >= local_prev * 1.05 and d >= local_next * 1.05:
            candidates.append((d, i))
    candidates.sort(reverse=True)
    cuts = []
    for d, i in candidates:
        if all(abs(i - c) > 4 for c in cuts):
            cuts.append(i)
        if len(cuts) >= 5:
            break
    if len(cuts) < 5:
        raise RuntimeError(f"only found {len(cuts)} scene cuts in scanned window")
    cuts.sort()

    used = [False] * n
    windows = []
    for cut in cuts:
        start = max(0, cut - 2)
        end = min(n - 1, cut + 1)
        for k in range(start, end + 1):
            used[k] = True
        windows.append({"kind": "cut", "start": start, "end": end, "cut": cut})
    # Static / limited animation hold: choose the calmest 12-frame window not used.
    static_len = 12
    best_static = None
    for start in range(0, n - static_len + 1):
        if any(used[start:start + static_len]):
            continue
        score = sum(diffs[i] for i in range(start + 1, start + static_len)) / (static_len - 1)
        if best_static is None or score < best_static[0]:
            best_static = (score, start)
    if best_static is None:
        raise RuntimeError("no contiguous window available for static hold")
    s_start = best_static[1]
    for k in range(s_start, s_start + static_len):
        used[k] = True
    windows.append({"kind": "static", "start": s_start, "end": s_start + static_len - 1})

    remaining = max(36, requested - (5 * 4 + static_len))
    base_len = remaining // 3
    lengths = [base_len, base_len, remaining - 2 * base_len]
    motion_labels = ["action", "pan", "character_motion"]
    for idx, wlen in enumerate(lengths):
        best = None
        for start in range(0, n - wlen + 1):
            if any(used[start:start + wlen]):
                continue
            score = sum(diffs[i] for i in range(start + 1, start + wlen)) / max(1, wlen - 1)
            if best is None or score > best[0]:
                best = (score, start)
        if best is None:
            raise RuntimeError("not enough decoded frames for motion windows")
        for k in range(best[1], best[1] + wlen):
            used[k] = True
        windows.append({"kind": "motion", "label": motion_labels[idx], "start": best[1], "end": best[1] + wlen - 1})

    windows.sort(key=lambda w: w["start"])
    selected = []
    segments = []
    for w in windows:
        base = len(selected)
        for k in range(w["start"], w["end"] + 1):
            selected.append(k)
        if w["kind"] == "cut":
            cut_pos = base + (w["cut"] - w["start"] - 1)
            segments.append({"start": cut_pos, "end": cut_pos, "label": "cut"})
        elif w["kind"] == "static":
            segments.append({"start": base, "end": base + (w["end"] - w["start"]), "label": "static"})
        else:
            segments.append({"start": base, "end": base + (w["end"] - w["start"]), "label": w["label"]})
    # Ensure at least 5 cut pairs and requested frame count.
    if len(selected) < 100 and requested <= 100:
        pass
    if len(selected) < 100:
        raise RuntimeError(f"selected only {len(selected)} frames")
    return selected, segments

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--serial", default="")
    ap.add_argument("--package", default="com.minhmc2077.aniclijava")
    ap.add_argument("--out", required=True)
    ap.add_argument("--frames", type=int, default=100)
    ap.add_argument("--resolution", default="640x360")
    args = ap.parse_args()
    if args.frames < 100:
        print("error: --frames must be >= 100", file=sys.stderr)
        return 2
    try:
        serial = adb_resolve(args.serial)
        cache_dir = f"/data/user/0/{args.package}/cache/media"
        ls = adb_shell(serial, f"find {cache_dir} -type f 2>/dev/null")
        cache_paths = {}
        for line in ls.splitlines():
            line = line.strip()
            if line:
                cache_paths[os.path.basename(line)] = line
        if not cache_paths:
            raise RuntimeError(f"no Media3 cache files found under {cache_dir}")
        work = tempfile.mkdtemp(prefix="anicli_fg_extract_")
        db_remote = f"/data/user/0/{args.package}/databases/exoplayer_internal.db"
        db_local = os.path.join(work, "exoplayer_internal.db")
        r = adb_exec_out(serial, f"cat {db_remote}")
        if r.returncode != 0 or not r.stdout:
            raise RuntimeError("cannot read ExoPlayer cache metadata database")
        with open(db_local, "wb") as f:
            f.write(r.stdout)
        for suffix in ("-wal", "-shm"):
            rw = adb_exec_out(serial, f"cat {db_remote}{suffix} 2>/dev/null")
            if rw.returncode == 0 and rw.stdout:
                with open(db_local + suffix, "wb") as f:
                    f.write(rw.stdout)
        episodes = find_episodes(db_local, set(cache_paths.keys()))
        if not episodes:
            raise RuntimeError("no reconstructable complete cached episode found")
        last_error = None
        ep_choice = None
        ep_path = None
        attempt_errors = []
        for ep in episodes[:6]:
            try:
                candidate = pull_episode(serial, cache_dir, ep, cache_paths, work)
                fps, src_w, src_h = probe_stream(candidate)
                analysis = decode_analysis(candidate, work)
                selected, segments = select_windows(analysis, args.frames)
                ep_choice = ep
                ep_path = candidate
                choice_fps = fps
                break
            except Exception as e:
                last_error = e
                attempt_errors.append(f"{ep['group']}: {e}")
                continue
        if ep_choice is None:
            raise RuntimeError("no cached episode produced a valid corpus: " + "; ".join(attempt_errors))

        if args.resolution == "source":
            out_w, out_h = src_w, src_h
            scale_filter = ""
        else:
            m = re.match(r"^(\d+)x(\d+)$", args.resolution)
            if not m:
                raise RuntimeError("invalid --resolution, use WIDTHxHEIGHT or source")
            out_w, out_h = int(m.group(1)), int(m.group(2))
            if out_w % 2 or out_h % 2:
                raise RuntimeError("--resolution must have even dimensions")
            scale_filter = f",scale={out_w}:{out_h}"
        expr = "+".join(f"eq(n\\,{i})" for i in selected)
        vf = f"select='{expr}'{scale_filter}"
        raw_path = os.path.join(work, "selected.yuv")
        cmd = ["ffmpeg", "-y", "-v", "error", "-i", ep_path, "-an", "-sn",
               "-vf", vf, "-fps_mode", "passthrough", "-f", "rawvideo", "-pix_fmt", "yuv420p", raw_path]
        r = run(cmd, capture_output=True, text=True)
        if r.returncode != 0:
            raise RuntimeError("frame extraction decode failed: " + r.stderr.strip()[-400:])
        raw = open(raw_path, "rb").read()
        frame_size = out_w * out_h * 3 // 2
        if len(raw) != frame_size * len(selected):
            raise RuntimeError(f"decoded {len(raw)} bytes expected {frame_size * len(selected)}")
        os.makedirs(os.path.join(args.out, "frames"), exist_ok=True)
        # Remove stale raw frames so manifest matches directory.
        frames_dir = os.path.join(args.out, "frames")
        for name in os.listdir(frames_dir):
            if name.endswith(".yuv"):
                os.remove(os.path.join(frames_dir, name))
        frames_meta = []
        for i, orig_idx in enumerate(selected):
            rel = f"frames/{i:06d}.yuv"
            with open(os.path.join(args.out, rel), "wb") as f:
                f.write(raw[i * frame_size:(i + 1) * frame_size])
            pts_ns = int(round(orig_idx * 1_000_000_000.0 / choice_fps))
            frames_meta.append({"path": rel, "pts_ns": pts_ns, "real": True})
        manifest = {
            "provenance": "RealCachedAnime",
            "package": args.package,
            "source_episode": ep_choice["group"],
            "source_path": cache_dir,
            "source_bytes": ep_choice["total_bytes"],
            "width": out_w,
            "height": out_h,
            "pixel_format": "yuv420p",
            "source_fps": choice_fps,
            "frames": frames_meta,
            "segments": segments,
            "synthetic_inputs_used": False,
        }
        with open(os.path.join(args.out, "manifest.json"), "w") as f:
            json.dump(manifest, f, indent=2)
            f.write("\n")
        print(f"Extracted {len(frames_meta)} real frames ({out_w}x{out_h}) from {ep_choice['group']} "
              f"({ep_choice['count']} segments, {ep_choice['total_bytes']} bytes) at {choice_fps:.3f} fps -> {args.out}")
        shutil.rmtree(work, ignore_errors=True)
        return 0
    except Exception as e:
        print(f"error: {e}", file=sys.stderr)
        return 2

if __name__ == "__main__":
    sys.exit(main())
