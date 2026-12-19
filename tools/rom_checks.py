#!/usr/bin/env python3
"""Read-only downloads of pinned public test ROMs; no ROMs are shipped."""
import argparse
import concurrent.futures
import hashlib
import pathlib
import subprocess
import tarfile
import time
import urllib.request
from PIL import Image, ImageChops

BLARGG = "https://raw.githubusercontent.com/retrio/gb-test-roms/c240dd7d700e5c0b00a7bbba52b53e4ee67b5f15"
MOON = "mts-20260714-0944-31510e1"
ASSETS = {
    "cpu_instrs.gb": (f"{BLARGG}/cpu_instrs/cpu_instrs.gb", "8c5e12f41e0ba5bbca796944f92ffe6de28809198682c4332e38d1b3cf56fcf2"),
    "instr_timing.gb": (f"{BLARGG}/instr_timing/instr_timing.gb", "646067b3d6c79fda810e9c3f1cb7c0efd5abb0a7ac06437c54e65720c15d9925"),
    "mem_timing.gb": (f"{BLARGG}/mem_timing/mem_timing.gb", "791cb418fd054b482a6ada5017e2405b96c2373a0f3914c6b23afeee76fa98ce"),
    "dmg-acid2.gb": ("https://github.com/mattcurrie/dmg-acid2/releases/download/v1.0/dmg-acid2.gb", "464e14b7d42e7feea0b7ede42be7071dc88913f75b9ffa444299424b63d1dff1"),
    "cgb-acid2.gbc": ("https://github.com/mattcurrie/cgb-acid2/releases/download/v1.1/cgb-acid2.gbc", "197fb0bcec544f0400527fc707e0a94f55435974986e6986b424ace5de81720e"),
    "dmg-ref.png": ("https://raw.githubusercontent.com/mattcurrie/dmg-acid2/8a98ce731f96dde032ffb22ec36dc985d78fdb18/img/reference-dmg.png", "ca966d50895c7efef05838590d148c2cbfd7fba57dab986f25b35b4da71abb57"),
    "cgb-ref.png": ("https://raw.githubusercontent.com/mattcurrie/cgb-acid2/04c6ca40cf75b6a93513fe596de4ab797efaff97/img/reference.png", "9ea9c262c5383353e77d715d021a0f7c5ccbe438f88082cb225756e50c4fdf01"),
    "mooneye.tar.xz": (f"https://gekkio.fi/files/mooneye-test-suite/{MOON}/{MOON}.tar.xz", "6d4fdda2f1d8d2f5f51b0ff3f6f3cc2fbae047aa395a39c82bda3a0e7cbd2641"),
}
ACCEPTED = [
    "acceptance/instr/daa.gb",
    "acceptance/ei_sequence.gb",
    "acceptance/timer/div_write.gb",
    "acceptance/timer/tima_reload.gb",
    "acceptance/oam_dma/basic.gb",
    "acceptance/oam_dma_start.gb",
    "acceptance/oam_dma_restart.gb",
    "acceptance/oam_dma_timing.gb",
    "acceptance/call_timing2.gb",
    "acceptance/ppu/stat_irq_blocking.gb",
    "acceptance/ppu/stat_lyc_onoff.gb",
    "emulator-only/mbc1/multicart_rom_8Mb.gb",
    "emulator-only/mbc2/bits_ramg.gb",
    "emulator-only/mbc5/rom_64Mb.gb",
]

def unpack_mooneye(archive, dest, full):
    with tarfile.open(archive, "r:xz") as tf:
        cases = {}
        for m in tf:
            p = pathlib.PurePosixPath(m.name)
            if p.is_absolute() or ".." in p.parts or len(p.parts)<3 or not m.isfile():
                continue
            relative = pathlib.PurePosixPath(*p.parts[1:])
            if relative.suffix != ".gb" or relative.parts[0] not in ("acceptance", "emulator-only"):
                continue
            key = str(relative)
            if not full and key not in ACCEPTED:
                continue
            path = dest.joinpath(*relative.parts)
            path.parent.mkdir(parents=True, exist_ok=True)
            with tf.extractfile(m) as f:
                path.write_bytes(f.read())
            cases[key] = path
        return cases

def fetch(directory, name):
    url, expected = ASSETS[name]
    target = directory / name
    if target.exists() and hashlib.sha256(target.read_bytes()).hexdigest() == expected:
        return target
    for attempt in range(3):
        try:
            with urllib.request.urlopen(url,timeout=18) as response:
                data = response.read(32*1024*1024)
            if hashlib.sha256(data).hexdigest() != expected:
                raise RuntimeError(f"Hash mismatch: {name}")
            target.write_bytes(data)
            return target
        except Exception:
            if attempt == 2:
                raise
            time.sleep(attempt+1)

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("runner", type=pathlib.Path)
    parser.add_argument("--cache", type=pathlib.Path, default=pathlib.Path("build/test-roms"))
    parser.add_argument("--mooneye-full", action="store_true", help="Report all acceptance and mapper tests, including revision-specific failures.")
    args = parser.parse_args()
    args.cache.mkdir(parents=True, exist_ok=True)
    runner = str(args.runner.resolve())
    with concurrent.futures.ThreadPoolExecutor(4) as pool:
        dict(zip(ASSETS, pool.map(lambda name: fetch(args.cache, name), ASSETS)))
    for name in ("cpu_instrs", "instr_timing", "mem_timing"):
        subprocess.run([runner, str(args.cache / (name+".gb")), "--frames","5300","--expect","Passed"],
                       check=True, timeout=90)
    for model, extension in (("dmg","gb"), ("cgb","gbc")):
        ppm=args.cache/(model+".ppm")
        subprocess.run([runner,str(args.cache/f"{model}-acid2.{extension}"),"--frames","90","--ppm",str(ppm)],check=True, timeout=30)
        with Image.open(ppm) as actual, Image.open(args.cache/(model+"-ref.png")) as expected:
            assert actual.size == expected.size and ImageChops.difference(actual.convert("RGB"),expected.convert("RGB")).getbbox() is None, model
        print(f"{model}-acid2: 23,040 matched pixels")
    cases=unpack_mooneye(args.cache/"mooneye.tar.xz",args.cache/"mooneye",args.mooneye_full)
    if not cases or (not args.mooneye_full and set(cases) != set(ACCEPTED)):
        raise RuntimeError(f"Missing test ROMs: {set(ACCEPTED)-set(cases)}")
    def run(case):
        key,path = case
        frames = "1800" if path.name=="bits_ramg.gb" else "300"
        result=subprocess.run([runner,str(path),"--frames",frames,"--mooneye"],capture_output=True,timeout=45)
        return key,result.returncode==0
    with concurrent.futures.ThreadPoolExecutor(3) as pool:
        results=list(pool.map(run,sorted(cases.items())))
    for key, passed in results:
        print(f"{'PASS' if passed else 'FAIL'} {key}")
    count=sum(passed for _,passed in results)
    print(f"Mooneye: {count}/{len(results)}")
    if count!=len(results):
        raise SystemExit(1)

if __name__=="__main__":
    main()
