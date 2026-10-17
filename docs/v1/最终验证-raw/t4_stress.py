import os, subprocess, time, struct, sys
from pathlib import Path
sys.path.insert(0,'/private/tmp'); import t4_indep as ind
ROOT='/private/tmp/t4-verify'; OUT=Path('/private/tmp/t4-stress'); OUT.mkdir(exist_ok=True)
for f in ('qmp.sock','trace.out','run.log'):
    try: os.remove(OUT/f)
    except FileNotFoundError: pass
cmd=['qemu-system-riscv64','-machine','virt','-m','512M','-nographic','-bios','default',
     '-kernel',ROOT+'/build/kernel.bin','-drive','if=none,file=/private/tmp/t4-disk4.img,format=raw,id=hd0',
     '-device','virtio-blk-device,drive=hd0','-global','virtio-mmio.force-legacy=false',
     '-chardev',f'file,id=trace,path={OUT}/trace.out','-device','virtio-serial-device',
     '-device','virtconsole,chardev=trace','-qmp',f'unix:{OUT}/qmp.sock,server=on,wait=off']
log=open(OUT/'run.log','wb'); t0=time.time(); p=subprocess.Popen(cmd,stdout=log,stderr=log)
syms=ind.elf_symbols(Path(ROOT+'/build/kernel.elf'))
seq_pa=ind.pa(syms['dsh_trace_seq'][0]); ring_pa=ind.pa(syms['dsh_trace_ring'][0])
while not (OUT/'qmp.sock').exists(): time.sleep(0.05)
q=ind.Qmp(str(OUT/'qmp.sock'))
bad=0; prev=-1; snapshots=0
try:
    while time.time()-t0 < 7.0:
        seq=struct.unpack('<Q',q.pmemsave(seq_pa,8,OUT/'s.bin'))[0]
        ring=q.pmemsave(ring_pa,8192,OUT/'r.bin')
        if seq==0: continue
        snapshots+=1
        valid=min(seq,512); oldest=0 if seq<=512 else seq%512
        ids=set(); torn=0
        for k in range(valid):
            slot=(oldest+k)%512
            eid,_,_,_=struct.unpack_from('<4I',ring,slot*16)
            ids.add(eid)
            if eid not in (1,2,3,4): torn+=1
        ok = seq>=prev and torn==0 and ids <= {1,2,3,4}
        if not ok:
            bad+=1; print('  BAD seq=%d prev=%d torn=%d ids=%s'%(seq,prev,torn,sorted(ids)))
        prev=seq
finally:
    p.kill(); p.wait(); log.close()
print('压力：%d 次快照，异常 %d 次；最后 seq=%d；trace.out=%d 字节'%(snapshots, bad, prev, os.path.getsize(OUT/'trace.out')))
