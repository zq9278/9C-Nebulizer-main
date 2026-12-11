"""Mist target and readback guards, without a USB probe."""
import struct
import sys
from pathlib import Path
from unittest.mock import MagicMock, patch

import pytest
from intelhex import IntelHex

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from device_io.factory import BASE, MIST, FactoryImage, MistImage, program_factory


@pytest.fixture
def image(tmp_path):
    fixture = IntelHex()
    fixture.frombytes(struct.pack("<II", 0x20002000, BASE + 9) + b"\x00\xbf", offset=BASE)
    path = tmp_path / "mist.hex"
    fixture.write_hex_file(str(path))
    return MistImage(path)


def test_cross_board_image_and_range_guard(image):
    assert len(image.data) == MIST.size and image.data[10:] == b"\xff" * (MIST.size-10)
    with pytest.raises(ValueError):
        FactoryImage(image.path)
    bad = IntelHex(str(image.path))
    bad[BASE + MIST.size] = 0
    bad.write_hex_file(str(image.path))
    with pytest.raises(ValueError, match="32 KiB"):
        MistImage(image.path)


@pytest.mark.parametrize("case", ["write", "verify", "main-board", "wrong-size", "protected", "bad-readback"])
def test_mist_jlink_guards(image, case):
    probe = MagicMock()
    probe.exec_command.return_value = 0
    probe.memory_read32.side_effect = lambda a, n: [
        (0x460 if case == "main-board" else MIST.device_id) if a == 0x40015800
        else (0 if case == "protected" else 0xAA)
    ]

    def read(address, length):
        if address == 0x1FFF75E0:
            return [128 if case == "wrong-size" else 32, 0]
        offset = address - BASE
        if case == "bad-readback" and offset == MIST.size-1024:
            return bytes(length)
        return image.data[offset:offset+length]

    probe.memory_read8.side_effect = read
    options = {"backend": "jlink", "serial": "123", "speed": 1000}
    with patch("pylink.JLink", return_value=probe):
        def perform():
            program_factory(options, image, lambda _: None, lambda _: None, True,
                            verify_only=case == "verify")

        if case in ("main-board", "wrong-size", "protected"):
            with pytest.raises(ValueError):
                perform()
        elif case == "bad-readback":
            with pytest.raises(IOError, match="08007C00"):
                perform()
        else:
            perform()
    probe.connect.assert_called_once_with("STM32G030F6", speed=1000)
    probe.memory_write32.assert_not_called()
    if case in ("write", "bad-readback"):
        probe.flash.assert_called_once_with(image.data, BASE)
    else:
        probe.flash.assert_not_called()
    if case == "write":
        probe.reset.assert_called_once_with(halt=False)
    else:
        probe.reset.assert_not_called()
    probe.close.assert_called_once()
