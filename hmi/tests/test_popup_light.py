import unittest

from nxwright.testing import SourceFolderRunner

SCREEN = SourceFolderRunner("app-us-l")


def crc16(data: bytes) -> int:
    crc = 0xFFFF
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ (0xA001 if crc & 1 else 0)
    return crc


def frame(payload: str) -> bytes:
    body = bytes((0x55, 0xBB, len(payload) & 0xFF, len(payload) >> 8)) + payload.encode()
    crc = crc16(body)
    return body + bytes((crc & 0xFF, crc >> 8))


BASE = {
    "defaultBcoColor": 0,
    "defaultFontColor": 65535,
    "dimValueNormal": 100,
    "entn.txt": "uuid.lamp",
    "pageIcons.tTmp1.txt": "",
    "pageIcons.tTmp2.txt": "uuid.lamp",
    "pageIcons.tTmp3.txt": "",
    "recmod": 1,
    "pColorWheel.x": 167,
    "pColorWheel.y": 69,
    "pColorWheel.w": 160,
    "pColorWheel.h": 160,
    "tmCooldown.en": 0,
}
BASE.update({f"b[{i}].type": 0 for i in range(27)})


class PopupLightTest(unittest.TestCase):
    def feed(self, payload: str) -> dict:
        return SCREEN.run(
            "popupLight",
            [("popupLight", "load"), ("tmSerial", "timer")],
            {**BASE, "serial buffer": frame(payload)},
            blank_fields=True,
        )

    def test_dot_is_placed_and_white_button_shown(self):
        values = self.feed(
            "entityUpdateDetail~uuid.lamp~~64909~1~50~disable~enable~Color~Temperature"
            "~Brightness~disable~100,50,63488~enable"
        )
        self.assertEqual(values["dotx.val"], 100)
        self.assertEqual(values["doty.val"], 50)
        self.assertEqual(values["dotc.val"], 63488)
        self.assertEqual(values["dotvalid.val"], 1)
        self.assertEqual(values["vis bWhite"], 1)
        self.assertIn(("cirs", 327, 149, 6, 63488), values["painted"])

    def test_disable_hides_the_dot(self):
        values = self.feed(
            "entityUpdateDetail~uuid.lamp~~64909~1~50~disable~enable~Color~Temperature"
            "~Brightness~disable~disable~disable"
        )
        self.assertEqual(values["dotvalid.val"], 0)
        self.assertEqual(values["vis bWhite"], 0)
        self.assertNotIn(("cirs", 247, 149, 6, 0), values.get("painted", []))

    def test_missing_trailing_fields_are_safe(self):
        values = self.feed(
            "entityUpdateDetail~uuid.lamp~~64909~1~50~disable~enable~Color~Temperature"
            "~Brightness~disable"
        )
        self.assertEqual(values["dotvalid.val"], 0)
        self.assertEqual(values["vis bWhite"], 0)

    def test_white_button_sends_the_framed_event(self):
        values = SCREEN.run(
            "popupLight",
            [("popupLight", "load"), ("bWhite", "down")],
            {**BASE, "entn.txt": "uuid.lamp"},
            blank_fields=True,
        )
        payload = "event,buttonPress2,uuid.lamp,white"
        expected = frame(payload)
        sent = values["sent"]
        raw = b""
        for entry in sent:
            if not isinstance(entry, tuple):
                raw += bytes([entry])
                continue
            first, second = entry
            if first == "printh":
                raw += bytes.fromhex(second)
            elif second == 2:
                raw += int(first).to_bytes(2, "little")
            else:
                raw += first.encode()
        opened = frame("event,pageOpenDetail,popupLight,uuid.lamp")
        self.assertEqual(raw, opened + expected, repr(sent))


if __name__ == "__main__":
    unittest.main()


SS_BASE = {
    "dimValue": 100,
    "dimValueNormal": 100,
    "defaultBcoColor": 0,
    "defaultFontColor": 65535,
    "pageIcons.vaTime.txt": "10:30?",
    "pageIcons.vaDate.txt": "",
    "recmod": 1,
}


class ScreensaverAmpmTest(unittest.TestCase):
    def run_time(self, payload: str) -> dict:
        return SCREEN.run(
            "screensaver",
            [("screensaver", "load"), ("tmSerial", "timer")],
            {**SS_BASE, "serial buffer": frame(payload)},
            blank_fields=True,
        )

    def test_ampm_field_is_shown_when_the_time_has_ampm(self):
        values = self.run_time("time~10:30?PM")
        self.assertEqual(values["tAMPM.txt"], "PM")
        self.assertEqual(values["vis tAMPM"], 1)

    def test_ampm_field_is_hidden_without_ampm(self):
        values = self.run_time("time~22:30")
        self.assertEqual(values["tAMPM.txt"], "")
        self.assertEqual(values["vis tAMPM"], 0)
