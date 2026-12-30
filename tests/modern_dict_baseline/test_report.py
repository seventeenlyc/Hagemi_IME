import unittest

from run_hosted import parse_report

CASE = dict(id="cl_01", category="common_legacy", expected_word="中国", pinyin="zhongguo")
HEADER = "id\tcategory\texpected_word\trank\ttop1\n"
ROW = "cl_01\tcommon_legacy\t中国\t1\t中国\n"
DIAG = b"CONTROL deploy_success=1 zh_hans_conversion=1\nMETRIC deploy_ms=100 generated_bytes=123 schema=luna_pinyin cases=1\nSUMMARY category=common_legacy total=1 top1=1 top10=1\n"


class ReportTest(unittest.TestCase):
    def check(self, row=ROW, diag=DIAG):
        return parse_report((HEADER + row).encode(), diag, [CASE])

    def test_positive(self):
        self.assertEqual(self.check()["groups"]["common_legacy"], dict(total=1, top1=1, top10=1))

    def test_negative(self):
        for row in ("", ROW + ROW, ROW.replace("cl_01", "wrong"), ROW.replace("\t1\t", "\t11\t"),
                    ROW.replace("\t1\t", "\t0\t"), ROW.replace("中国\n", "其他\n"), ROW.rstrip()):
            with self.subTest(row=row), self.assertRaises(ValueError):
                self.check(row)
        for diag in (b"", DIAG.replace(b"zh_hans_conversion=1", b"zh_hans_conversion=0"), DIAG.replace(b"top1=1", b"top1=0"), DIAG + DIAG,
                     DIAG.replace(b"generated_bytes=123", b"generated_bytes=0")):
            with self.subTest(diag=diag), self.assertRaises(ValueError):
                self.check(diag=diag)


if __name__ == "__main__":
    unittest.main()
