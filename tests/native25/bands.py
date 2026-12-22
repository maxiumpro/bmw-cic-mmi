"""Offline PCI transfer tests. With --history, build the .15 code from local Git."""
import argparse
import subprocess as sp

from run import scratch, here, root, cc, windows, test_weights

OLD='bf880fd926c328507379042ba7a5ab30bf8dcb13'

def historical(folder):
    sub='com/c64avc/'
    files=sp.check_output(['git','ls-tree','-r','--name-only',OLD,'--',sub],cwd=root,text=True)
    for rel in files.splitlines():
        if not (rel.endswith('.h') or rel.endswith('/yuvpack.c') or rel.endswith('/pcim.c')):
            continue
        dest=(folder/rel).resolve()
        if not dest.is_relative_to(folder.resolve()): raise ValueError(rel)
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_bytes(sp.check_output(['git','show',OLD+':'+rel],cwd=root))
    (folder/sub/'shim/rgbout.c').write_bytes(sp.check_output(['git','show',OLD+':'+sub+'shim/rgbout.c'],cwd=root))
    return folder/sub

def check(tmp, folder, flags, sanitize):
    exe=tmp/('bands.exe' if windows else 'bands')
    shim=folder/'shim'
    pack=tmp/'pack.c'
    pack.write_text('#include <stdlib.h>\n#ifdef _WIN32\n#define _rotl host_rotl\n#endif\n#include "yuvpack.c"\n')
    opts=['-fuse-ld=lld','-D_CRT_SECURE_NO_WARNINGS'] if windows else []
    if sanitize: opts+=['-fsanitize=address','-fno-omit-frame-pointer']
    sp.run([cc,'-O2','-std=c11',*flags,*opts,'-I',folder/'src','-I',shim,'-I',shim/'c64x',
            here/'bands.c',shim/'pcim.c',pack,'-o',exe],check=True)
    sp.run([exe],check=True,timeout=120)

if __name__=='__main__':
    parser=argparse.ArgumentParser()
    parser.add_argument('--asan',action='store_true')
    parser.add_argument('--history',action='store_true')
    parser.add_argument('--weights',action='store_true')
    parser.add_argument('--height',type=int,default=160)
    args=parser.parse_args()
    with scratch() as tmp:
        if args.weights:
            test_weights(tmp,args.asan)
        elif args.history:
            import shutil
            old=tmp/'legacy'
            try:
                check(tmp,historical(old),['-DRGBOUT_EARLY=1','-DCHECK_OLD'],args.asan)
            finally:
                if old.resolve().parent==tmp.resolve() and old.is_dir() and not old.is_symlink():
                    shutil.rmtree(old)
        else:
            check(tmp,root/'com/c64avc',['-DRGBOUT_EARLY_BAND_ROWS='+str(args.height)],args.asan)
