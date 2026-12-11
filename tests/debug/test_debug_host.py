"""Run after tools/run_tests.py and a Debug firmware build. No hardware needed."""
from pathlib import Path
import struct
import sys
import unittest
from unittest.mock import patch

ROOT=Path(__file__).resolve().parents[2]
sys.path.insert(0,str(ROOT/'tools'))
from device_io.protocol import ACQUIRE, RELEASE, decode_snapshot, validate_params
from device_io.transport import ElfImage, Session

class FakeLink:
    def __init__(self,image):
        self.base=image.address
        self.ram=bytearray((ROOT/'build/tests/debug_mailbox.bin').read_bytes())
        self.flash={a:bytearray(b) for a,b in image.segments}
        self.writes=[]
        self.paused=False
        self.short_write=False
        self.auto_ack=False
        self.advance=False
        self.reject=None
        self.closed=False
        struct.pack_into('<II',self.ram,24,0,0)
        self.ram[32:88]=bytes(56)
    def halted(self):return self.paused
    def close(self):self.closed=True
    def memory_read8(self,address,count):
        if address==self.base and self.advance:
            self.publish()
        if self.base<=address<self.base+len(self.ram):
            return list(self.ram[address-self.base:address-self.base+count])
        for base,blob in self.flash.items():
            if base<=address<base+len(blob):return list(blob[address-base:address-base+count])
        raise IOError('invalid address')
    def memory_write8(self,address,data):
        self.writes.append((address-self.base,bytes(data)))
        self.ram[address-self.base:address-self.base+len(data)]=bytes(data)
        return len(data)-(1 if self.short_write else 0)
    def memory_write32(self,address,data):
        result=self.memory_write8(address,struct.pack('<'+'I'*len(data),*data))
        if address-self.base==32 and data[0] and self.auto_ack:
            seq,session,cmd=struct.unpack_from('<III',self.ram,32)
            error=0x40 if cmd==self.reject else 0
            struct.pack_into('<4I',self.ram,72,seq,session,cmd,error)
            if not error and cmd==ACQUIRE:struct.pack_into('<II',self.ram,24,session,1)
            if not error and cmd==RELEASE:struct.pack_into('<II',self.ram,24,0,0)
        return result
    def publish(self):
        seq,uptime=struct.unpack_from('<II',self.ram,16)
        struct.pack_into('<II',self.ram,16,seq+2,uptime+100)

class HostTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):cls.image=ElfImage(ROOT/'build/debug/nebulizer.elf')
    def setUp(self):
        self.link=FakeLink(self.image); self.now=0.
        self.session=Session(self.link,self.image,clock=lambda:self.now)
    def ack(self,error=0):
        seq,cmd,_=self.session.pending
        struct.pack_into('<4I',self.link.ram,72,seq,self.session.session,cmd,error)
    def test_connect_observer_never_writes(self):
        self.session.heartbeat();self.session.read_snapshot();self.session.events()
        self.assertEqual(self.link.writes,[])
        with self.assertRaises(RuntimeError):self.session.submit(0x20)
        self.assertEqual(self.link.writes,[])
    def test_wrong_elf_flash_blocks_all_writes(self):
        self.link.flash[next(iter(self.link.flash))][0]^=1
        with self.assertRaisesRegex(ValueError,'Flash'):Session(self.link,self.image)
        self.assertEqual(self.link.writes,[])
    def test_padding_excluded_and_data_verified(self):
        ordered=sorted(self.image.segments)
        for (a,b),(c,_) in zip(ordered,ordered[1:]):
            self.assertLessEqual(a+len(b),c)
            for address in range(a+len(b),c):
                self.assertFalse(any(s<=address<s+len(d) for s,d in self.image.segments))
        address,blob=self.image.segments[-1]
        self.assertGreaterEqual(len(blob),4)
        self.link.flash[address][3]^=1
        with self.assertRaisesRegex(ValueError,f'0x{address+3:08X}'):
            Session(self.link,self.image)
        self.assertEqual(self.link.writes,[])
    def test_short_flash_read(self):
        with patch.object(self.link,'memory_read8',return_value=[]):
            with self.assertRaises(IOError):self.image.verify(self.link)
        self.assertEqual(self.link.writes,[])
    def test_word_write_requires_four_bytes(self):
        self.session.write_word(64,123)
        self.assertEqual(struct.unpack_from('<I',self.link.ram,64)[0],123)
        for count in (0,1,2,3):
            with patch.object(self.link,'memory_write32',return_value=count):
                with self.assertRaises(IOError):self.session.write_word(64,456)
    def test_commit_order_and_ack_identity(self):
        self.session.submit(ACQUIRE)
        self.assertEqual([offset for offset,data in self.link.writes],[64,68,32,36,32])
        self.assertEqual(len(self.link.writes[-1][1]),4)
        self.assertIsNone(self.session.response())
        self.ack();struct.pack_into('<I',self.link.ram,76,999)
        self.assertIsNone(self.session.response())
        self.ack();self.assertEqual(self.session.response(),(ACQUIRE,0));self.assertTrue(self.session.owned)
    def test_timeout_no_retransmit(self):
        self.session.submit(ACQUIRE); before=len(self.link.writes)
        self.now=6
        with self.assertRaises(TimeoutError):self.session.response()
        self.assertEqual(before,len(self.link.writes))
    def test_other_owner_heartbeat_untouched(self):
        struct.pack_into('<II',self.link.ram,24,999,1)
        with self.assertRaises(RuntimeError):self.session.submit(ACQUIRE)
        self.assertEqual(self.link.writes,[])
    def test_crc_and_torn_snapshot_rejected(self):
        self.link.ram[110]^=1
        with self.assertRaises(ValueError):self.session.read_snapshot()
        self.link.ram[110]^=1;struct.pack_into('<I',self.link.ram,16,3)
        with self.assertRaises(RuntimeError):self.session.read_snapshot()
    def test_stale_and_reset_and_halt(self):
        self.now=3
        with self.assertRaisesRegex(RuntimeError,'两秒'):self.session.read_snapshot()
        self.now=0;self.link.publish();self.session.read_snapshot()
        struct.pack_into('<I',self.link.ram,16,2)
        with self.assertRaisesRegex(RuntimeError,'重启'):self.session.read_snapshot()
        self.link.paused=True
        with self.assertRaisesRegex(RuntimeError,'暂停'):self.session.read_snapshot()
    def test_short_write_does_not_commit(self):
        self.session.owned=True;self.link.short_write=True
        with self.assertRaises(IOError):self.session.submit(0x20)
        self.assertEqual(self.link.writes[-1][0],32)
        self.assertEqual(self.link.writes[-1][1],bytes(4))
    def test_event_history_and_overrun(self):
        events,lost=self.session.events()
        self.assertEqual([e['sequence'] for e in events],list(range(5,21)))
        self.assertEqual(lost,0)
        self.session.event_cursor=1
        events,lost=self.session.events();self.assertEqual(lost,3);self.assertEqual(len(events),16)
    def test_c_encoded_snapshot(self):
        snap=self.session.snapshot
        self.assertEqual(snap['config']['target_temp_deci_c'],420)
        self.assertEqual(snap['runtime']['state'],2)
        self.assertEqual(snap['threshold'],300)
        self.assertEqual(snap['full_power'],1000)

if __name__=='__main__':unittest.main(verbosity=2)
