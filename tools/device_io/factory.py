"""Headless factory image validation and SWD programming adapters."""
from pathlib import Path
import hashlib
import struct
import sys
from dataclasses import dataclass
from fw_update.protocol import APP_BASE, META_BASE, RAM_END, validate_app, metadata_bytes
from .transport import open_daplink_session

BASE, SIZE = 0x08000000, 128*1024

@dataclass(frozen=True)
class FlashTarget:
    name: str
    size: int
    device_id: int
    daplink: str
    jlink: str

MAIN = FlashTarget('主控板', SIZE, 0x460, 'stm32g070cbtx', 'STM32G070CB')
MIST = FlashTarget('雾化板', 32*1024, 0x466, 'stm32g030f6px', 'STM32G030F6')

class FactoryImage:
    target = MAIN

    def __init__(self,path):
        from intelhex import IntelHex
        self.path=Path(path)
        hexfile=IntelHex(str(self.path))
        if hexfile.addresses()!=list(range(BASE,BASE+SIZE)):
            raise ValueError('需要完整 128 KiB 工厂 HEX（Boot + App + 有效记录），不能选择独立 App HEX')
        self.data=bytes(hexfile.tobinarray(start=BASE,size=SIZE))
        sp,pc=struct.unpack_from('<II',self.data)
        if sp!=RAM_END or not pc&1 or not BASE<=(pc&~1)<APP_BASE:
            raise ValueError('Boot 栈顶或 Reset 向量错误')
        at=META_BASE-BASE
        length=struct.unpack_from('<I',self.data,at+8)[0]
        if not 192<=length<=META_BASE-APP_BASE:raise ValueError('App 长度错误')
        app=self.data[APP_BASE-BASE:APP_BASE-BASE+length]
        validate_app(app)
        if self.data[at:at+40]!=metadata_bytes(app):raise ValueError('App CRC32 或工厂有效记录错误')
        if any(x!=255 for x in self.data[APP_BASE-BASE+length:at]+self.data[at+40:]):
            raise ValueError('工厂镜像保留区含非 FF 数据')
        self.app_length=length
        self.sha256=hashlib.sha256(self.data).hexdigest()

class MistImage:
    """Standalone CubeMX Intel HEX, with the unwritten Flash tail erased."""
    target = MIST

    def __init__(self, path):
        from intelhex import IntelHex
        self.path = Path(path)
        if self.path.suffix.lower() != '.hex' or self.path.stat().st_size > 2*1024*1024:
            raise ValueError('请选择雾化板 Intel HEX 文件')
        image = IntelHex(str(self.path))
        segments = image.segments()
        end = BASE + self.target.size
        if not segments or segments[0][0] != BASE or segments[0][1] < BASE+8 or segments[-1][1] > end:
            raise ValueError('雾化板镜像必须从 0x08000000 开始，且所有数据均在 32 KiB Flash 内')
        stack, reset = struct.unpack('<II', image.tobinstr(start=BASE, size=8))
        entry = reset & ~1
        if stack != 0x20002000 or not reset & 1 or entry < BASE+8 or not any(
            start <= entry and entry+2 <= stop for start, stop in segments
        ):
            raise ValueError('雾化板镜像栈顶或复位向量与 STM32G030F6 工程不匹配')
        self.app_length = sum(stop-start for start, stop in segments)
        self.data = image.tobinstr(start=BASE, size=self.target.size)
        self.sha256 = hashlib.sha256(self.data).hexdigest()

def verify_image(read,image,progress=lambda n:None,*,start_progress=70):
    digest = hashlib.sha256()
    size = len(image.data)
    for at in range(0,size,1024):
        expected=image.data[at:at+1024]
        actual=bytes(read(BASE+at,len(expected)))
        if actual!=expected:
            raise IOError(f'工厂镜像读回校验失败：0x{BASE+at:08X}；未复位运行')
        digest.update(actual)
        progress(start_progress+(at+len(expected))*(100-start_progress)//size)
    if digest.digest()!=hashlib.sha256(image.data).digest():
        raise IOError('工厂镜像读回 SHA256 不匹配；未复位运行')

def check_target(read,read32,target):
    device_id = read32(0x40015800) & 0xFFF
    raw_size = bytes(read(0x1FFF75E0,2))
    if len(raw_size) != 2:
        raise IOError('Flash 容量寄存器读回不完整')
    size = int.from_bytes(raw_size,'little')
    if (device_id, size*1024) != (target.device_id, target.size):
        actual = next((item for item in (MAIN, MIST)
                       if (item.device_id, item.size) == (device_id, size*1024)), None)
        label = actual.name+' ' if actual else ''
        hint = '；烧录雾化板请打开「雾化 PCBA 烧录」' if actual == MIST and target == MAIN else ''
        raise ValueError(f'当前探针接到{label}（DEV_ID 0x{device_id:03X} / {size} KiB），'
                         f'此功能需要{target.name}（0x{target.device_id:03X} / {target.size//1024} KiB）{hint}')

def check_device(read,read32,target=MAIN):
    check_target(read,read32,target)
    option=read32(0x40022020)
    if option&255!=0xAA:
        raise ValueError('芯片读保护状态不允许烧录；本模块不自动解锁或修改 Option Bytes')

def safe_outputs(read32,write32):
    # Same pin levels as board_emergency_off(), with the core halted.
    write32(0x40021034,read32(0x40021034)|3)  # RCC IOPENR
    write32(0x50000418,1<<(1+16))           # PB1 triac off
    write32(0x50000400,(read32(0x50000400)&~(3<<2))|(1<<2))
    write32(0x50000000,read32(0x50000000)&~(3<<14))  # PA7 release
    write32(0x5000000C,read32(0x5000000C)&~(3<<14))
    write32(0x50000018,1<<6)                # PA6 inverted fan off
    write32(0x50000000,(read32(0x50000000)&~(3<<12))|(1<<12))

def program_factory(options,image,log,progress,run=True,*,verify_only=False):
    config = image.target
    operation = '仅读回校验' if verify_only else '擦写工厂镜像（含 Boot）' if config == MAIN else '擦写雾化板固件'
    start_progress = 0 if verify_only else 70
    if options['backend']=='daplink':
        from pyocd.core.session import Session
        from pyocd.probe.cmsis_dap_probe import CMSISDAPProbe
        from pyocd.flash.loader import FlashLoader
        class FactorySession(Session):
            def _load_user_script(self):pass
        probes=[p for p in CMSISDAPProbe.get_all_connected_probes() if p.unique_id==options['serial']]
        if len(probes)!=1:raise RuntimeError('找不到唯一的 DAPLink 探针，请刷新探针')
        pack_options={}
        if getattr(sys,'frozen',False):
            packs=list((Path(sys._MEIPASS)/'flash-packs').glob('*.pack'))
            if packs:pack_options['pack']=[str(p) for p in packs]
        # After reset_and_halt() STM32G0 runs on 16 MHz HSI; 4 MHz SWD on CMSIS-DAP
        # flying leads glitches DHCSR polling during sector erase ("core #0 is not halted").
        speed_hz = min(int(options['speed']) * 1000, 1_000_000)
        make_session = lambda: FactorySession(probes[0],auto_open=False,options={
            'target_override':config.daplink,'connect_mode':'halt','no_config':True,
            'auto_unlock':False,'resume_on_disconnect':False,'frequency':speed_hz,
            'dap_protocol':'swd','cache.enable_memory':False,'cache.read_code_from_elf':False,
            'pack.debug_sequences.enable':False,**pack_options})
        session = open_daplink_session(make_session, probes[0], speed_hz, halt_on_recover=True)
        try:
            target=session.target
            if not verify_only:
                try:
                    target.reset_and_halt()
                except Exception:
                    target.halt()
            else:
                target.halt()
            target.read32(0xE000EDF0)
            check_device(target.read_memory_block8,target.read32,config)
            log('DAPLink：'+operation)
            if not verify_only:
                if config == MAIN:
                    safe_outputs(target.read32,target.write32);target.flush()
                loader=FlashLoader(session,progress=lambda p:progress(int(p*70)),
                    chip_erase='sector',smart_flash=False,trust_crc=False,no_reset=True)
                loader.add_data(BASE,image.data);loader.commit()
                target.halt()
            verify_image(target.read_memory_block8,image,progress,start_progress=start_progress)
            if run and not verify_only:target.reset()
        except Exception:
            try:session.target.halt()
            except Exception:pass
            raise
        finally:session.close()
    elif options['backend']=='jlink':
        import pylink
        library=pylink.library.Library(dllpath=options['dll']) if options.get('dll') else None
        link=pylink.JLink(lib=library)
        connected = False
        stage = f"打开探针 {options['serial']}"
        try:
            link.open(serial_no=int(options['serial']))
            stage = '配置探针'
            for cmd in ('SetAllowFlashCache = 0','SetEnableMemCache = 0'):
                if link.exec_command(cmd)<0:raise RuntimeError('J-Link 不支持关闭缓存：'+cmd)
            link.set_tif(pylink.enums.JLinkInterfaces.SWD)
            stage = f"SWD 连接 {config.jlink}（{options['speed']} kHz）"
            link.connect(config.jlink,speed=options['speed'])
            connected = True
            stage = '暂停目标并检查芯片'
            link.halt()
            def read32(a):return link.memory_read32(a,1)[0]
            def write32(a,v):
                if link.memory_write32(a,[v])!=4:raise IOError('安全输出寄存器写入失败')
            check_device(link.memory_read8,read32,config)
            log('J-Link：'+operation)
            if not verify_only:
                stage = '写入 Flash'
                if config == MAIN:safe_outputs(read32,write32)
                link.flash(image.data,BASE);progress(70)
                link.halt()
            stage = '回读 Flash'
            verify_image(link.memory_read8,image,progress,start_progress=start_progress)
            stage = '校验后复位'
            if run and not verify_only:link.reset(halt=False)
        except Exception as exc:
            if connected:
                try:link.halt()
                except Exception:pass
            if isinstance(exc, pylink.errors.JLinkException):
                raise RuntimeError(f'J-Link 在「{stage}」失败：{exc}') from exc
            raise
        finally:link.close()
    else:raise ValueError('未知探针类型')
    log(f'完整 {config.size//1024} KiB 读回 SHA256 校验通过；'+(
        '已复位运行' if run and not verify_only else '需运行时请手动复位'))

