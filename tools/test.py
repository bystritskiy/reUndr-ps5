#!/usr/bin/env python3
from pathlib import Path
import subprocess,shutil,hashlib,struct,os
root=Path(__file__).resolve().parent.parent
out=root/'build/tests';out.mkdir(parents=True,exist_ok=True)
headers=out/'include';headers.mkdir(exist_ok=True)
api=headers/'ps5platform'
if not api.exists(): api.symlink_to((root/'build/deps/PS5_Vulkan/.deps/native/ps5-payload-sdk/target/include/ps5platform').resolve())
common=[shutil.which('clang'),'-O1','-g','-fsanitize=address,undefined','-fno-omit-frame-pointer','-pthread','-DNFSU1_PS5=1','-I'+str(root/'ps5/compat'),'-I'+str(root/'ps5/src'),'-I'+str(root/'upstream/xboxrecomp/src'),'-I'+str(headers)]
for name,sources in [('port_ui',['ps5/src/port_ui.c']),('xbe_check',['ps5/src/xbe_check.c','ps5/src/sha256.c']),('path',['upstream/xboxrecomp/src/kernel/kernel_path.c']),('disc_image',['ps5/src/disc_image.c']),('ui_text',['ps5/src/ui_text.c','ps5/src/port_ui.c']),('fmv',['ps5/src/fmv_replace.c','ps5/src/fmv_video.c']),('pad',['ps5/src/pad_map.c']),('input',['ps5/src/input_ps5.c','ps5/src/pad_map.c']),('audio',['ps5/src/audio_ps5.c']),('audio_surround',['ps5/src/audio_ps5.c']),('audio_native',['ps5/src/audio_native.c']),('audio_enhance',[]),('apu_surround',['upstream/xboxrecomp/src/apu/apu_dsp.c']),('memory',['ps5/src/memory_ps5.c','upstream/xboxrecomp/src/kernel/guest_vmem.c']),('hd',['ps5/src/hd_textures.c','ps5/src/sha256.c']),('fast_time',[])]:
    binary=out/name
    extra=[]
    if name in ('hd','fmv'):
        fixture=out/f'{name}-fixture';fixture.mkdir(exist_ok=True)
        extra=['-DNFS_HD_ROOT="'+str(fixture)+'"']
    if name=='fmv':
        dav1d=Path(subprocess.check_output(['brew','--prefix','dav1d'],text=True).strip())
        extra+=['-I'+str(dav1d/'include'),'-L'+str(dav1d/'lib'),'-ldav1d','-Wl,-rpath,'+str(dav1d/'lib')]
        subprocess.run(['ffmpeg','-v','error','-y','-f','lavfi','-i','color=gray:s=64x64:r=30,geq=lum=30+N:cb=128:cr=128',
                        '-frames:v','120','-pix_fmt','yuv420p','-c:v','libsvtav1','-preset','12','-crf','4','-g','120',
                        str(fixture/'test.ivf')],check=True,stderr=subprocess.DEVNULL)
    subprocess.run(common+extra+[str(root/'ps5/tests'/f'{name}_test.c')]+[str(root/s) for s in sources]+['-o',str(binary)],check=True)
    result=subprocess.run([str(binary)],capture_output=True,text=True,timeout=25)
    (out/f'{name}.log').write_text(result.stdout+result.stderr)
    print(result.stdout+result.stderr,end='');result.check_returncode()
    if name=='audio_surround':
        result=subprocess.run([str(binary),'fallback'],capture_output=True,text=True,timeout=25)
        print(result.stdout+result.stderr,end='');result.check_returncode()
    if name in ('hd','fmv'):
        result=subprocess.run([str(binary),'invalid'],capture_output=True,text=True,timeout=25)
        print(result.stdout+result.stderr,end='');result.check_returncode()
    if name=='hd':
        for mode in ('preload','p8'):
            result=subprocess.run([str(binary),mode],capture_output=True,text=True,timeout=25)
            print(result.stdout+result.stderr,end='');result.check_returncode()
        # hdpatch on the console (hd_textures.c), keyed and encrypted here with hashlib as tools/hdpatch does
        top=out/'hd-patch';shutil.rmtree(top,ignore_errors=True);(top/'hdpatch/files').mkdir(parents=True);(top/'hd').mkdir()
        (top/'hd/old.txt').write_text('previous pack')
        (top/'hd/fmv').mkdir();(top/'hd/fmv/na_boot.fmv').write_bytes(b'movie')
        (top/'hd/manifest.bin').write_bytes(b'an older pack')  # a pack: moved aside, never deleted
        key=lambda src:hashlib.sha256(b'reUndr hdpatch 1\0'+src).digest()
        def fnv(b):
            h=0xcbf29ce484222325
            for c in b: h=((h^c)*0x100000001b3)&(2**64-1)
            return h
        src=[bytes(10*r+k+1 for k in range(8)) for r in range(5)]
        names=['a'*32+'.rgba','a'*32+'.rgba','b'*32+'.rgba','c'*32+'.rgba']
        image=b'NHD1'+struct.pack('<III',8,8,256)+bytes(k*7&255 for k in range(256))
        (fixture/names[2]).write_bytes(image)
        recs=b''.join(struct.pack('<9I48s',12,4,4,8,0x1111*(r+1),8,8,fnv(src[r])&0xffffffff,fnv(src[r])>>32,names[r].encode()) for r in range(4))
        (top/'hdpatch/manifest.bin').write_bytes(struct.pack('<4sIII',b'NHDX',1,4,84)+recs)
        (fixture/('d'*32+'.rgba')).write_bytes(image)    # the release's own pack: records 0x3333, 0x4444, 0x5555
        (fixture/'manifest.bin').write_bytes(struct.pack('<4sIII',b'NHDX',1,3,84)+b''.join(struct.pack('<9I48s',12,4,4,8,0x1111*(r+1),8,8,
            fnv(src[r])&0xffffffff,fnv(src[r])>>32,(names[2] if r==2 else 'd'*32+'.rgba').encode()) for r in (2,3,4)))
        pad=lambda r:hashlib.shake_256(key(src[r])+names[r].encode()).digest(len(image))
        enc=lambda r:bytes(x^y for x,y in zip(image,pad(r)))
        (top/'hdpatch/files'/names[0]).write_bytes(enc(0))
        (top/'hdpatch/files'/names[3]).write_bytes(enc(3)[:-1]+bytes([enc(3)[-1]^1]))
        sha=hashlib.sha256(image).digest();wrap1=bytes(x^y for x,y in zip(key(src[0]),key(src[1])))
        rows=[bytes(32)+sha+struct.pack('<II',len(image),1),wrap1+sha+struct.pack('<II',len(image),1),
              bytes(32)+sha+struct.pack('<II',len(image),2),bytes(32)+sha+struct.pack('<II',len(image),1)]
        (top/'hdpatch/index.bin').write_bytes(struct.pack('<4sIII',b'NHDP',1,4,72)+b''.join(rows))
        env=dict(os.environ,NFSU1_HD_DIR=str(top/'hd'))
        for run in (1,2):
            result=subprocess.run([str(binary),'patch'],capture_output=True,text=True,timeout=25,env=env)
            print(result.stdout+result.stderr,end='');result.check_returncode()
            baks=sorted(top.glob('hd.bak-*'))
            assert len(baks)==1 and (baks[0]/'old.txt').read_text()=='previous pack',baks
            assert (top/'hd/fmv/na_boot.fmv').read_bytes()==b'movie' and not (baks[0]/'fmv').exists()
            assert (top/'hd'/names[0]).read_bytes()==image and not (top/'hd'/names[2]).exists() and not (top/'hd'/names[3]).exists()
            assert (top/'hd/manifest.bin').read_bytes()==(top/'hdpatch/manifest.bin').read_bytes()
            assert (top/'hd/hdpatch.id').read_text().upper()==hashlib.sha256((top/'hdpatch/index.bin').read_bytes()).hexdigest().upper()
            if run==1: (top/'hd'/names[2]).write_bytes(image)   # copied by an older version: goes, the release's shows
        (top/'hd'/names[2]).write_bytes(image+b'x')      # not that copy: the player's own file stays
        result=subprocess.run([str(binary),'prepare',str(top/'not-mounted')],capture_output=True,text=True,timeout=25,env=env)
        print(result.stdout+result.stderr,end='');result.check_returncode()
        assert (top/'hd'/names[2]).read_bytes()==image+b'x';(top/'hd'/names[2]).unlink()
        shutil.rmtree(top/'hdpatch')                     # deleted to save space: what never opened still comes from the release
        result=subprocess.run([str(binary),'patch'],capture_output=True,text=True,timeout=25,env=env)
        print(result.stdout+result.stderr,end='');result.check_returncode()
        print('HD patch: previous hd kept once, files opened once and kept')
        # the whole patch at the start: a game folder whose texture packs (TPK) are read as nfs_assets.py reads them
        import sys;sys.path.insert(0,str(root/'tools'));import nfs_assets
        def sampled(b):                                  # nv2a_vk.c bytes_hash()
            v=2166136261^len(b);step=max(4,len(b)//256)&~3
            for i in range(0,len(b)-3,step): v=((v^struct.unpack_from('<I',b,i)[0])*16777619)&0xffffffff
            return ((v^struct.unpack_from('<I',b,len(b)-4)[0])*16777619)&0xffffffff
        def chunk(ident,body): return struct.pack('<II',ident,len(body))+body
        def tpk(rows,blob,compressed=None):              # rows: (hash, format, offset, palette, size, palette size)
            recs=b''.join(struct.pack('<12s24sI8x4I4xHH6xB45x',b'',b'T%d'%h,h,o,p,s,ps,4,4,1) for h,f,o,p,s,ps in rows)
            fmts=b''.join(struct.pack('<12sI44x',b'',f) for h,f,o,p,s,ps in rows)
            body=chunk(0x33310004,recs)+chunk(0x33310005,fmts)+(chunk(0x33310003,compressed) if compressed is not None else b'')
            return body,chunk(0x33320001,bytes(0x78)+blob)
        top=out/'hd-prepare';shutil.rmtree(top,ignore_errors=True);(top/'hdpatch/files').mkdir(parents=True);(top/'game/TRACKS').mkdir(parents=True)
        dxt=bytes(range(40,48));p8=bytes(k%3 for k in range(16));pal=bytes(range(128));lz=bytes(range(60,68))*2
        body_a,blob_a=tpk([(1,0x0C,0,0,8,0),(2,0x0B,136,8,16,128)],dxt+pal+p8)   # this palette sits before its indices
        packed=nfs_assets.jdlz_encode(lz)
        body_b,_=tpk([(3,0x0E,0,0,16,0)],b'',bytes(20))
        head=chunk(0x00034110,b'not a texture pack')    # chunks before the pack, as in the game files
        a=chunk(0xB3300000,body_a+blob_a)
        b_without=chunk(0xB3300000,body_b+chunk(0x33320001,bytes(0x78)))
        at=len(head)+len(a)+len(b_without)
        b=chunk(0xB3300000,body_b.replace(chunk(0x33310003,bytes(20)),chunk(0x33310003,struct.pack('<5I',3,at+8,len(packed),0,0)))
                +chunk(0x33320001,bytes(0x78)))
        container=head+a+b+chunk(0,packed)               # the compressed bytes sit at an absolute offset
        assert len(head+a+b)==at and container[at+8:at+8+len(packed)]==packed
        (top/'game/TRACKS/T.BIN').write_bytes(container)
        (top/'game/MOVIES').mkdir();(top/'game/MOVIES/m.mad').write_bytes(b'\xff'*64)   # not a chunk file
        rows=list(nfs_assets.textures(container))
        assert [(r['format'],nfs_assets.texture_payload(container,r)) for r in rows]==[(0x0C,dxt),(0x0B,p8),(0x0E,lz)]
        srcs=[(0x0C,dxt,dxt),(0x0B,p8+pal,p8),(0x0E,lz,lz),(0x0C,b'release only',b'release only')]
        plain=[b'NHD1'+struct.pack('<III',8,8,256)+bytes((k*(r+3))&255 for k in range(256)) for r in range(4)]
        names=[('%032x.rgba'%(r+1)) for r in range(4)]
        record=lambda r,name:struct.pack('<9I48s',srcs[r][0],4,4,len(srcs[r][1]),sampled(srcs[r][2]),8,8,fnv(srcs[r][1])&0xffffffff,fnv(srcs[r][1])>>32,name.encode())
        order=sorted(range(3),key=lambda r:sampled(srcs[r][2]))
        recs=b''.join(record(r,names[r]) for r in order)
        (top/'hdpatch/manifest.bin').write_bytes(struct.pack('<4sIII',b'NHDX',1,3,84)+recs)
        for r in range(3):
            pad=hashlib.shake_256(key(srcs[r][1])+names[r].encode()).digest(len(plain[r]))
            (top/'hdpatch/files'/names[r]).write_bytes(bytes(x^y for x,y in zip(plain[r],pad)))
        # the release's pack: a texture the patch lacks, and its own art for one the patch has (the patch's shows)
        (fixture/names[3]).write_bytes(plain[3])
        (fixture/'manifest.bin').write_bytes(struct.pack('<4sIII',b'NHDX',1,2,84)
            +b''.join(record(r,names[3]) for r in sorted((0,3),key=lambda r:sampled(srcs[r][2]))))
        (top/'hdpatch/index.bin').write_bytes(struct.pack('<4sIII',b'NHDP',1,3,72)+b''.join(
            bytes(32)+hashlib.sha256(plain[r]).digest()+struct.pack('<II',len(plain[r]),1) for r in order))
        env=dict(os.environ,NFSU1_HD_DIR=str(top/'hd'))
        result=subprocess.run([str(binary),'prepare',str(top/'not-mounted')],capture_output=True,text=True,timeout=25,env=env)
        print(result.stdout+result.stderr,end='');result.check_returncode()
        assert not (top/'hd/hdpatch.done').exists(),'done without reading the game'   # a USB folder not there yet
        assert '0 of 3 records opened' in result.stderr and result.stderr.count('not opened: ')==3,result.stderr
        assert '2 of 5 in RAM' in result.stdout,result.stdout   # the release's two, the patch's files are not there
        for run in (1,2):
            result=subprocess.run([str(binary),'prepare',str(top/'game')],capture_output=True,text=True,timeout=25,env=env)
            print(result.stdout+result.stderr,end='');result.check_returncode()
            assert all((top/'hd'/names[r]).read_bytes()==plain[r] for r in range(3)),'a file did not open at the start'
            assert not (top/'hd'/names[3]).exists() and '4 of 5 in RAM' in result.stdout,result.stdout   # not the release's hidden record
            assert ('3 of 3 records opened' in result.stderr)==(run==1) and 'patch: opened ' not in result.stderr,result.stderr
            assert (top/'hd/hdpatch.done').read_text()==(top/'hd/hdpatch.id').read_text()
            assert ('HD prepare: progress 0' in result.stdout)==(run==2),result.stdout   # the second start does not read the game
        print('HD prepare: DXT, P8 and JDLZ textures open at the start beside the release art; the second start waits for nothing')
        # a patch larger than the free space: said so, the pack stays, nothing is read
        big=out/'hd-bigpatch';shutil.rmtree(big,ignore_errors=True);(big/'hdpatch').mkdir(parents=True);(big/'hd').mkdir()
        (big/'hd/manifest.bin').write_bytes(b'an older pack')
        (big/'hdpatch/manifest.bin').write_bytes(struct.pack('<4sIII',b'NHDX',1,4096,84)+recs[:84]*4096)
        (big/'hdpatch/index.bin').write_bytes(struct.pack('<4sIII',b'NHDP',1,4096,72)+b''.join(
            bytes(32)+struct.pack('<I28xII',i,0xffffffff,1) for i in range(4096)))
        result=subprocess.run([str(binary),'prepare',str(top/'game')],capture_output=True,text=True,timeout=25,env=dict(os.environ,NFSU1_HD_DIR=str(big/'hd')))
        print(result.stdout+result.stderr,end='');result.check_returncode()
        assert 'progress 0, needs 0 MB' not in result.stdout and 'HD prepare: progress 0' in result.stdout and 'MB free' in result.stderr
        assert (big/'hd/manifest.bin').read_bytes()==b'an older pack' and not list(big.glob('hd.bak-*'))
        print('HD patch: not enough free space leaves the pack as it is')
        # a patch whose manifest does not match its index (2 records, index 3): the pack stays, no walk
        bad=out/'hd-badpatch';shutil.rmtree(bad,ignore_errors=True);shutil.copytree(top/'hdpatch',bad/'hdpatch');(bad/'hd').mkdir()
        (bad/'hd/manifest.bin').write_bytes(b'an older pack')
        (bad/'hdpatch/manifest.bin').write_bytes(struct.pack('<4sIII',b'NHDX',1,2,84)+recs[:2*84])
        result=subprocess.run([str(binary),'prepare',str(top/'game')],capture_output=True,text=True,timeout=25,env=dict(os.environ,NFSU1_HD_DIR=str(bad/'hd')))
        print(result.stdout+result.stderr,end='');result.check_returncode()
        assert (bad/'hd/manifest.bin').read_bytes()==b'an older pack' and not list(bad.glob('hd.bak-*')) and not (bad/'hd/hdpatch.id').exists()
        assert 'HD prepare: progress 0' in result.stdout and 'does not match its index' in result.stderr,result.stdout+result.stderr
        print('HD patch: a manifest that does not match its index leaves the pack as it is')
