#!/usr/bin/env python3
import os,subprocess,time,select

BUILD=os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),"build")
ISO=os.path.join(BUILD,"japos.iso")
DISK=os.path.join(BUILD,"disk-adduser.img")
LOG=os.path.join(BUILD,"adduser-smoke.log")
MON=os.path.join(BUILD,"adduser-smoke.monitor")

def run():
    if os.path.exists(MON): os.unlink(MON)
    if os.path.exists(LOG): os.unlink(LOG)
    subprocess.run(["dd","if=/dev/zero","of="+DISK,"bs=1M","count=64","status=none"],check=True)
    subprocess.run(["mke2fs","-q","-t","ext2","-b","1024","-F",DISK],check=True)
    code="/usr/share/OVMF/OVMF_CODE_4M.fd"; vars_src="/usr/share/OVMF/OVMF_VARS_4M.fd"
    vars_copy=os.path.join(BUILD,"OVMF_VARS_adduser.fd")
    if os.path.exists(code) and os.path.exists(vars_src):
        open(vars_copy,'wb').write(open(vars_src,'rb').read())
        ovmf=["-drive","if=pflash,format=raw,readonly=on,file="+code,"-drive","if=pflash,format=raw,file="+vars_copy]
    else:
        ovmf=[]
    cmd=["qemu-system-x86_64","-m","256M","-cpu","qemu64,+rdrand,+rdseed"]+ovmf+[
        "-cdrom",ISO,"-serial","stdio","-display","none",
        "-monitor","unix:"+MON+",server,nowait",
        "-drive","file="+DISK+",format=raw,if=none,id=disk0","-device","ahci,id=ahci0","-device","ide-hd,drive=disk0,bus=ahci0.0",
        "-netdev","user,id=net0","-device","e1000,netdev=net0,mac=52:54:00:12:34:56"]
    p=subprocess.Popen(cmd,stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
    log=open(LOG,'ab'); buf=b''
    def read_until(needle,timeout=90):
        nonlocal buf
        end=time.time()+timeout; enc=needle.encode()
        while enc not in buf:
            rem=end-time.time()
            if rem<=0: raise TimeoutError(needle+"\nTAIL:\n"+buf[-1500:].decode(errors='ignore'))
            r,_,_=select.select([p.stdout],[],[],min(rem,1))
            if not r:
                if p.poll() is not None: raise RuntimeError("qemu exited\n"+buf[-1500:].decode(errors='ignore'))
                continue
            ch=os.read(p.stdout.fileno(),65536)
            if not ch: raise RuntimeError("closed\n"+buf[-1500:].decode(errors='ignore'))
            buf+=ch; log.write(ch); log.flush()
        return buf.decode(errors='ignore')
    def send(t): p.stdin.write((t+"\n").encode()); p.stdin.flush()
    try:
        read_until("login",120)
        send("new"); read_until("New username",30); send("badcolon")
        read_until("New password",30); send("bad:pass")
        out=read_until("invalid password",30)
        out += read_until("login",30)
        assert "invalid password" in out.lower(), "colon password should be rejected"
        send("new"); read_until("New username",30); send("alice")
        read_until("New password",30); send("secret123")
        out=read_until("created",30)
        out += read_until("login",30)
        assert "created" in out.lower(), "user should be created"
        send("alice"); read_until("password",30); send("secret123")
        read_until("japos>",40)
        send("echo ADDUSER_SMOKE_OK")
        read_until("ADDUSER_SMOKE_OK",20)
        print("ADDUSER_SMOKE_OK")
        return 0
    finally:
        try: p.kill(); p.wait(timeout=5)
        except: pass
        log.close()

if __name__=='__main__':
    raise SystemExit(run())
