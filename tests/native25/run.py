"""Offline H.264 -> NV12 -> UYVY regression at 25 fps. No target SDK needed."""
from pathlib import Path
import argparse
import os
import re
import struct
import subprocess as sp
import uuid
from contextlib import contextmanager

here = Path(__file__).resolve().parent
root = here.parents[1]
src = root / 'com/c64avc/src'
shim = src.parent / 'shim'
cc = os.getenv('CC', 'clang')
windows = os.name == 'nt'
previous = 'e0040cd0db2b3ee820be44ee5cd8b6c04258d994'
motion = 'b8040c4ab74c761c34538ff50a16e75a0489e31a'


@contextmanager
def scratch():
    folder = here / 'build' / uuid.uuid4().hex
    folder.mkdir(parents=True)
    try:
        yield folder
    finally:
        for file in folder.iterdir():
            file.unlink()
        folder.rmdir()


def build(tmp, baseline=False, wide=False):
    exe = tmp / (('old' if baseline else 'pci60' if wide else 'video') + ('.exe' if windows else ''))
    pack = tmp / 'pack.c'
    pack.write_text('#include <stdlib.h>\n#ifdef _WIN32\n#define _rotl host_rotl\n#endif\n#include "yuvpack.c"\n')
    opts = ['-fuse-ld=lld', '-D_CRT_SECURE_NO_WARNINGS'] if windows else []
    if args.asan:
        opts += ['-fsanitize=address', '-fno-omit-frame-pointer']
    if wide:
        opts.append('-DRGBOUT_PCI_60K=1')
    if baseline:
        rev = motion if args.motion else previous if args.previous else '63fe5dd98dd4b8541e465d3bde2a0494231d7f43'
        ref = rev+':com/c64avc/shim/rgbout.c'
        (tmp/'rgbout.c').write_bytes(sp.check_output(['git', 'show', ref], cwd=root))
        (tmp/'rgbout.h').write_bytes(sp.check_output(['git', 'show', ref[:-1]+'h'], cwd=root))
        opts += ['-I', tmp]
        if args.compare:
            opts.append('-DBASELINE')
    sources = sorted(src.glob('*.c'))
    if baseline:
        # All controls include the split-row fix. Only --compare predates
        # the reuse logic. --motion isolates the weight optimization.
        rev = motion if args.motion else previous if args.previous else 'fdb6eb2f2f9be51da3f58ccd06d65bf56a0d2fc1'
        ref = rev+':com/c64avc/src/c64avc_dec.c'
        (tmp/'c64avc_dec.c').write_bytes(sp.check_output(['git', 'show', ref], cwd=root))
        # Keep the control free of the identity-weight shortcut too.
        mc = tmp/'c64avc_mc.c'
        mc.write_bytes(sp.check_output(['git', 'show', rev+':com/c64avc/src/c64avc_mc.c'], cwd=root))
        sources[sources.index(src/'c64avc_mc.c')] = mc
    # The host harness includes this file to check its private helpers.
    sources.remove(src/'c64avc_dec.c')
    sp.run([cc, '-O2', '-std=c11', *opts, '-I', src, '-I', shim, '-I', shim/'c64x',
            here/'video_host.c', *sources, shim/'pcim.c', pack, '-o', exe], check=True)
    return exe


def test_weights(tmp, sanitize):
    exe = tmp / ('weights.exe' if windows else 'weights')
    opts = ['-fuse-ld=lld', '-D_CRT_SECURE_NO_WARNINGS'] if windows else []
    if sanitize:
        opts += ['-fsanitize=address', '-fno-omit-frame-pointer']
    others = sorted(p for p in src.glob('*.c') if p.name != 'c64avc_mc.c')
    sp.run([cc, '-O2', '-std=c11', *opts, '-I', src, here/'weights.c', *others, '-o', exe], check=True)
    sp.run([exe], check=True, timeout=60)


def test_offer(tmp):
    body = (root/'cpl/src/cic/cicplay.c').read_text(encoding='utf8')
    fn = body[body.index('static int mirror_fps('):body.index('/* Starts the mirroring receiver')]
    test = tmp/'offer.c'
    test.write_text('#include <stdio.h>\n#define CPL_MIRROR_FPS_TXT "test-limit.txt"\n'+fn+
                    'int main(void){printf("%d",mirror_fps(20)); return 0;}\n')
    exe = tmp/('offer.exe' if windows else 'offer')
    opts = ['-fuse-ld=lld', '-D_CRT_SECURE_NO_WARNINGS'] if windows else []
    sp.run([cc, *opts, test, '-o', exe], check=True)
    limits = {None:20, '':20, '25':25, '25\r\n':25, ' 15 ':15, '5':5, '60':60,
              '0':20, '-2':20, '99':20, '250':20, 'abc':20, '25fps':20, '25 15':20}
    for text, expected in limits.items():
        if text is not None:
            (tmp/'test-limit.txt').write_bytes(text.encode('ascii'))
        if int(sp.check_output([exe], cwd=tmp)) != expected:
            raise ValueError(text)
    print('Mirror limits OK:',len(limits),flush=True)


def clip(tmp, bins, name, width, scene, params, frames=75):
    ff = ['ffmpeg', '-v', 'error', '-y']
    h264 = sp.check_output([*ff, '-f', 'lavfi', '-i', scene, '-frames:v', str(frames), '-an',
                            '-pix_fmt', 'yuv420p', '-c:v', 'libx264', '-preset', 'veryfast',
                            '-qp', '22', '-threads', '1', '-x264-params',
                            'threads=1:bframes=0:cabac=1:ref=1:weightp=0:scenecut=0:keyint=25'+params,
                            '-f', 'h264', 'pipe:1'])
    stream, ref = tmp/'video.bin', tmp/'reference.nv12'
    with stream.open('wb') as out:
        for nal in re.split(b'\x00\x00(?:\x00)?\x01', h264):
            if nal:
                out.write(struct.pack('<I', len(nal)))
                out.write(nal)
    sp.run([*ff, '-threads', '1', '-f', 'h264', '-i', 'pipe:0', '-pix_fmt', 'nv12',
            '-f', 'rawvideo', ref], check=True, input=h264)
    print(name, flush=True)
    for rep in range(args.runs):
        for exe in bins[::(-1 if rep%2 else 1)]:
            if rep and exe.stem == 'pci60':
                continue  # count segments only; desktop DMA has no physical IRQ cost
            print(exe.stem, rep, end=' ', flush=True)
            env = {**os.environ, 'MOTION_CHECKS':'1'} if name == 'motion' and rep == 0 else None
            sp.run([exe, stream, ref, str(width), str(frames)], check=True, env=env)
    for exe in bins:
        if exe.stem != 'old':
            print(exe.stem, 'stress', end=' ', flush=True)
            sp.run([exe, stream, ref, str(width), str(frames)], check=True,
                   env={**os.environ, 'INTERRUPT_ROWS':'1'})


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    comparison = parser.add_mutually_exclusive_group()
    comparison.add_argument('--compare', action='store_true', help='also compile the PR2 rgbout.c from git')
    comparison.add_argument('--previous', action='store_true', help='compare against the earlier 25 fps branch')
    comparison.add_argument('--motion', action='store_true', help='compare with the pre-weight C64x motion code')
    parser.add_argument('--pci60', action='store_true', help='also run the opt-in 60 KiB host experiment')
    parser.add_argument('--kernels', action='store_true', help='isolate scanner, window advance and descriptor setup')
    parser.add_argument('--asan', action='store_true', help='instrument the desktop video tests with AddressSanitizer')
    parser.add_argument('--runs', type=int, default=1)
    parser.add_argument('--long', action='store_true', help='two 60 second clips (~1.4 GB free required)')
    args = parser.parse_args()
    if args.runs < 1:
        parser.error('runs must be positive')
    base = 'testsrc2=size=1280x480:rate=25'
    with scratch() as path:
        test_offer(path)
        test_weights(path, args.asan)
        sp.run([cc, '-std=c11', '-fsyntax-only', '-I', src, '-I', shim, '-I', shim/'c64x',
                shim/'shim.c', shim/'avcd_c64avc.c'], check=True)
        exe = [build(path)]
        if args.pci60:
            exe.append(build(path, wide=True))
        if args.compare or args.previous or args.motion:
            exe.append(build(path, True))
        if args.kernels:
            for rep in range(args.runs):
                for program in exe[::(-1 if rep%2 else 1)]:
                    print(program.stem, rep, end=' ', flush=True)
                    sp.run([program, '--kernels'], check=True)
            raise SystemExit(0)
        clip(path, exe, 'motion', 1280, base, '')
        clip(path, exe, 'dashboard', 1280,
             'color=c=0x202932:s=1280x480:r=25:d=3,drawgrid=w=160:h=120:t=8:c=orange[a];'
             'color=c=0x181923:s=1280x480:r=25:d=3,drawgrid=w=640:h=240:t=12:c=blue[b];'
             '[a][b]xfade=transition=slideleft:duration=0.64:offset=1,format=yuv420p', '')
        clip(path, exe, 'pan', 1280, 'testsrc2=s=1920x480:r=25,crop=1280:480:8*n:0', ':slice-max-mbs=397')
        clip(path, exe, 'fade', 1280, base+',fade=in:0:40,fade=out:50:25', ':weightp=1')
        clip(path, exe, 'still', 1280, 'smptebars=s=1280x480:r=25', '')
        clip(path, exe, 'panel', 1280, 'color=c=gray:s=1280x480:r=25,drawbox=x=0:y=180:w=iw:h=80:c=blue:t=fill:enable=mod(n\\,2)', ':slice-max-mbs=1199')
        clip(path, exe, 'mirror', 1040, 'testsrc2=s=1040x480:r=25', ':ref=3')
        clip(path, exe, 'mirror-pan', 1040, 'testsrc2=s=1904x480:r=25,crop=1040:480:10*n:0', ':slice-max-mbs=191:ref=3')
        clip(path, exe, 'recovery', 1280, 'testsrc2=s=1280x480:r=25:d=0.4,tpad=stop_mode=clone:stop_duration=3', ':slice-max-mbs=397')
        if args.long:
            clip(path, exe, 'long-full', 1280, base, ':slice-max-mbs=1199', 1500)
            clip(path, exe, 'long-mirror', 1040, 'testsrc2=s=1040x480:r=25', ':ref=3:weightp=1', 1500)
