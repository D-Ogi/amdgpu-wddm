# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests of tools/docs/status_map.py: the verdict rule, the preprocessor and the treemap. Standard library only.

python -m unittest discover -s tools/docs
"""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import status_map as sm  # noqa: E402

SAMPLE = r'''
#define TRACED(Name) static NTSTATUS Traced##Name(HANDLE h) { return Logged(#Name, Name(h)); }
static NTSTATUS Logged(const char* n, NTSTATUS s) { GuardLog("%s", n); return s; }
NTSTATUS RealWork(HANDLE h) { Device* d = (Device*)h; d->State = 3; return STATUS_SUCCESS; }
NTSTATUS LogOnly(HANDLE h) { UNREFERENCED_PARAMETER(h); GuardLog("called"); return STATUS_SUCCESS; }
NTSTATUS Refuses(HANDLE h) { if (!h) return STATUS_INVALID_PARAMETER; GuardLog("no"); return STATUS_NOT_SUPPORTED; }
NTSTATUS ZeroOnly(HANDLE h, ARGS* a) { RtlZeroMemory(a, sizeof(*a)); a->Count = 0; return STATUS_SUCCESS; }
NTSTATUS Forward(HANDLE h) { return RealWork(h); }
NTSTATUS ForwardStub(HANDLE h) { return LogOnly(h); }
TRACED(RealWork)
TRACED(LogOnly)
HRESULT Either(Dev* d) { return d->lost.load() ? D3DDDIERR_DEVICEREMOVED : E_NOTIMPL; }
HRESULT CallsEither(Dev* d, void* a) { if (!a) return E_INVALIDARG; return Either(d); }
void Intake(Dev* d, Stage stage) { if (stage == Stage::Mesh) { report(d, E_NOTIMPL); return; } d->shader = Build(d); }
void CreateVs(Dev* d) { Intake(d, Stage::Standard); }
void CreateMs(Dev* d) { Intake(d, Stage::Mesh); }
void Nothing(Dev* d) {}
void Partly(Dev* d, int k) { if (k == 2) { report(d, E_NOTIMPL); return; } Engine(d, k); }
'''


class BodyBraceTests(unittest.TestCase):
    """The qualifiers between the parameter list and the body (status_map.body_brace)."""

    def brace(self, tail: str) -> int:
        """The index of the brace in the tail alone, with text before it so that an offset is in use."""
        prefix = "void f()"
        found = sm.body_brace(prefix + tail, len(prefix))
        return found - len(prefix) if found >= 0 else -1

    def test_the_qualifiers_that_can_come_before_a_body(self):
        for tail in ("{", " {", "\n{", " const {", " const noexcept {", " noexcept(true) {",
                     " noexcept ( noexcept(x) {", " override final {", " const override {", " throw() {",
                     " throw ( ) {", " -> int {", " -> std::vector<int>* {", " const -> const T& {",
                     " -> unsigned long long {", " noexcept -> bool {", " -> int override {", "->int{",
                     " ->\t\tT\t\t{", " -> int noexcept(true) {", " -> T throw() {", " -> A -> B {",
                     " -> T noexcept (x) {", " -> T throw () {", " -> T const noexcept\t(x) {"):
            with self.subTest(tail=tail):
                self.assertEqual(self.brace(tail), tail.index("{"))

    def test_the_brace_inside_a_noexcept_expression_is_not_the_body(self):
        for tail in (" noexcept(T{}) {", " -> int noexcept(T{}) {"):
            with self.subTest(tail=tail):
                self.assertEqual(self.brace(tail), len(tail) - 1)

    def test_what_is_not_a_body(self):
        for tail in (";", " = 0;", " : member(0) {", " + 1 {", " constant {", "->{", " noexcept(x {", "", "   ",
                     " -> int; {", " throw(int) {", " [[nodiscard]] {", " ->noexcept(x) {", " -> int (x) {"):
            with self.subTest(tail=tail):
                self.assertEqual(self.brace(tail), -1)

    def test_a_long_run_of_arrows_and_tabs_ends_in_linear_time(self):
        # Code scanning alert py/redos: with the earlier expression each "\t\t->" doubled the number of ways to
        # divide the white space, so this text took 2**n steps before the answer "no body".
        import time
        text = "void f()" + "->" + "\t\t->" * 5000 + "\t\t!"
        start = time.perf_counter()
        self.assertEqual(sm.body_brace(text, len("void f()")), -1)
        self.assertLess(time.perf_counter() - start, 2.0)


class VerdictTests(unittest.TestCase):
    def test_functions_after_long_generated_data(self):
        text = 'static const char data[] = "' + 'a' * 20000 + '";\n'
        text += 'int RealWork(void) { return Engine(); }\n'
        text += 'void Calls(void) { callback(); p->method(); }\n'
        source = sm.Source(sm.REPO / 'driver/kmd/generated-test.c', text)
        functions = sm.find_functions(source)
        self.assertEqual(set(functions), {'RealWork', 'Calls'})
        self.assertEqual(functions['RealWork'][0].ret, 'int')

    @classmethod
    def setUpClass(cls):
        src = sm.Source(Path("sample.c"), SAMPLE)
        cls.src = src
        cls.judge = sm.Judge(sm.find_functions(src))

    def v(self, name):
        return self.judge.verdict(name, self.src)

    def test_real_work_is_done(self):
        self.assertTrue(self.v("RealWork")["done"])

    def test_log_only_is_not_done(self):
        self.assertFalse(self.v("LogOnly")["done"])

    def test_refusal_is_not_done(self):
        self.assertFalse(self.v("Refuses")["done"])

    def test_zeroing_is_not_done(self):
        self.assertFalse(self.v("ZeroOnly")["done"])

    def test_forwarder_takes_the_verdict_of_its_target(self):
        self.assertTrue(self.v("Forward")["done"])
        self.assertFalse(self.v("ForwardStub")["done"])

    def test_macro_generated_wrappers(self):
        self.assertTrue(self.v("TracedRealWork")["done"])
        self.assertFalse(self.v("TracedLogOnly")["done"])

    def test_ternary_and_called_failures(self):
        self.assertFalse(self.v("Either")["done"])
        self.assertFalse(self.v("CallsEither")["done"])

    def test_constant_argument_refused_by_the_callee(self):
        self.assertTrue(self.v("CreateVs")["done"])
        self.assertFalse(self.v("CreateMs")["done"])

    def test_empty_body_is_not_done(self):
        self.assertFalse(self.v("Nothing")["done"])

    def test_partial(self):
        v = self.v("Partly")
        self.assertTrue(v["done"])
        self.assertTrue(v.get("partial"))

    def test_missing_definition(self):
        self.assertFalse(self.v("NoSuchFunction")["done"])


class TextTests(unittest.TestCase):
    def test_clean_keeps_lines(self):
        text = 'a /* x\ny */ b // c\n"s;t" d'
        out = sm.clean(text)
        self.assertEqual(out.count("\n"), text.count("\n"))
        self.assertNotIn(";", out)

    def test_is_failure(self):
        self.assertTrue(sm.is_failure("E_NOTIMPL"))
        self.assertTrue(sm.is_failure("(x ? STATUS_NOT_SUPPORTED : E_FAIL)".split("?", 1)[1].split(":")[0]))
        self.assertFalse(sm.is_failure("S_OK"))
        self.assertFalse(sm.is_failure("hr"))


class TreemapTests(unittest.TestCase):
    def test_squarify_areas_and_bounds(self):
        values = [48, 29, 25, 19, 18, 17, 15, 6, 4]
        rects = sm.squarify(values, 0, 0, 840, 330)
        self.assertEqual(len(rects), len(values))
        total = sum(values)
        for v, (x, y, w, h) in zip(values, rects):
            self.assertAlmostEqual(w * h, v / total * 840 * 330, delta=1e-6)
            self.assertGreaterEqual(x, -1e-9)
            self.assertGreaterEqual(y, -1e-9)
            self.assertLessEqual(x + w, 840 + 1e-6)
            self.assertLessEqual(y + h, 330 + 1e-6)

    def test_svg_is_deterministic(self):
        metric = {"title": "T", "subtitle": "S", "groups": [
            {"name": "A", "slots": [{"name": "a", "done": True, "reason": "r"}] * 5},
            {"name": "B", "slots": [{"name": "b", "done": False, "reason": "r"}] * 3}]}
        self.assertEqual(sm.treemap_svg(metric), sm.treemap_svg(metric))
        self.assertIn("5 of 8 slots done", sm.treemap_svg(metric))
        self.assertNotIn("url(#newer)", sm.treemap_svg(metric))

    def test_newer_slots_are_drawn_but_not_counted(self):
        metric = {"title": "T", "subtitle": "S", "declared_label": "WDDM 2.9", "groups": [
            {"name": "A", "slots": [{"name": "a", "done": True, "reason": "r"}] * 2
             + [{"name": "n", "done": False, "reason": "r", "targeted": False}] * 3
             + [{"name": "m", "done": False, "reason": "r"}]}]}
        svg = sm.treemap_svg(metric)
        self.assertIn("2 of 3 slots done", svg)
        self.assertEqual(svg.count('fill="url(#newer)"'), 3 + 1)  # three cells and the legend key
        self.assertIn("newer than WDDM 2.9 (not targeted yet)", svg)
        self.assertEqual(sm.counts(metric), (2, 3, 0))
        self.assertEqual(sm.counts(metric, every=True), (2, 6, 0))

    def test_not_applicable_and_optional_cells_are_marked(self):
        def slot(name, done, cls):
            return {"name": name, "done": done, "reason": "r", "applicability": {"class": cls, "reason": "why",
                                                                                 "source": "doc"}}
        metric = {"title": "T", "subtitle": "S", "groups": [
            {"name": "A", "slots": [slot("a", True, "applicable"), slot("b", False, "applicable"),
                                    slot("c", False, "optional"), slot("d", False, "not-applicable"),
                                    slot("e", True, "optional")]}]}
        svg = sm.treemap_svg(metric)
        self.assertIn("2 of 5 slots done (40.00%), applicable 1 of 2 (50.00%)", svg)
        self.assertEqual(svg.count('fill="url(#na)"'), 1 + 1)        # one cell and the legend key
        self.assertEqual(svg.count('fill="url(#optional)"'), 1 + 1)  # the optional slot that is not done
        self.assertIn(">not applicable</text>", svg)
        self.assertEqual(sm.counts(metric, applicable=True), (1, 2, 0))
        self.assertEqual(sm.class_counts(metric), {"applicable": 2, "optional": 2, "not-applicable": 1})


class ApplicabilityTests(unittest.TestCase):
    @staticmethod
    def metric():
        return {"id": "d3d12-ddi", "groups": [{"name": "G", "slots": [{"name": "pfnA"}, {"name": "pfnB"}]}]}

    @staticmethod
    def entry(cls="applicable"):
        return {"class": cls, "reason": "why", "source": "doc"}

    def test_every_slot_gets_its_class(self):
        m = self.metric()
        sm.classify(m, {"d3d12-ddi": {"G/pfnA": self.entry(), "G/pfnB": self.entry("optional")}})
        self.assertEqual([s["applicability"]["class"] for s in m["groups"][0]["slots"]], ["applicable", "optional"])

    def test_slot_without_a_class_stops_the_script(self):
        with self.assertRaises(SystemExit) as e:
            sm.classify(self.metric(), {"d3d12-ddi": {"G/pfnA": self.entry()}})
        self.assertIn("G/pfnB", str(e.exception))

    def test_class_of_an_unknown_slot_stops_the_script(self):
        with self.assertRaises(SystemExit) as e:
            sm.classify(self.metric(), {"d3d12-ddi": {"G/pfnA": self.entry(), "G/pfnB": self.entry(),
                                                      "G/pfnGone": self.entry()}})
        self.assertIn("G/pfnGone", str(e.exception))

    def test_unknown_class_or_missing_reason_stops_the_script(self):
        for bad in (self.entry("maybe"), {"class": "optional", "reason": "", "source": "doc"}):
            with self.assertRaises(SystemExit):
                sm.classify(self.metric(), {"d3d12-ddi": {"G/pfnA": self.entry(), "G/pfnB": bad}})

    def test_kernel_mode_keys_are_member_names(self):
        m = {"id": "kmd-ddi", "groups": [{"name": "Family", "slots": [{"name": "DxgkDdiX"}]}]}
        sm.classify(m, {"kmd-ddi": {"DxgkDdiX": self.entry("not-applicable")}})
        self.assertEqual(sm.slot_class(m["groups"][0]["slots"][0]), "not-applicable")

    def test_committed_file_classifies_every_committed_slot(self):
        import json
        table = json.loads(sm.APPLICABILITY.read_text(encoding="utf-8"))
        doc = json.loads(sm.JSON_PATH.read_text(encoding="utf-8"))
        for metric in doc["metrics"]:
            sm.classify(metric, table)


class LabelTests(unittest.TestCase):
    def test_version_label(self):
        self.assertEqual(sm.version_label("WDDM2_9"), "WDDM 2.9")
        self.assertEqual(sm.version_label("WDDM2_1_5"), "WDDM 2.1.5")
        self.assertEqual(sm.version_label("WIN8"), "WIN8")


class SummaryChartAndReadmeTests(unittest.TestCase):
    @staticmethod
    def slot(name, done, cls="applicable", targeted=True, func=None, since=None):
        s = {
            "name": name,
            "done": done,
            "reason": "r",
            "targeted": targeted,
            "applicability": {"class": cls, "reason": "why", "source": "doc"},
        }
        if func is not None:
            s["function"] = func
        if since is not None:
            s["since"] = since
        return s

    def sample_metrics(self):
        s = self.slot
        kmd = {
            "id": "kmd-ddi",
            "title": "Kernel-mode DDI",
            "declared_label": "WDDM 2.9",
            "header": {"wdk": "10.0.26100.0"},
            "interface_versions": {"values": {"WDDM2_9": 1, "WDDM3_0": 2}},
            "groups": [
                {"name": "Memory & paging", "slots": [s("DxgkDdiMemA", True), s("DxgkDdiMemB", True)]},
                {"name": "Display", "slots": [s("DxgkDdiDispA", True), s("DxgkDdiDispB", True),
                                              s("DxgkDdiDispC", True), s("DxgkDdiDispD", False)]},
                {"name": "Present", "slots": [s("DxgkDdiPresA", True), s("DxgkDdiPresB", False)]},
                {"name": "Recovery", "slots": [s("DxgkDdiRecA", False), s("DxgkDdiRecB", False),
                                               s("DxgkDdiOpt", False, cls="optional"),
                                               s("DxgkDdiNa", False, cls="not-applicable"),
                                               s("DxgkDdiNew", False, cls="optional", targeted=False, since="WDDM3_0")]},
                {"name": "Virtualization", "slots": [s("DxgkDdiVirt", False, cls="not-applicable")]},
            ],
        }
        umd = {
            "id": "d3d12-ddi",
            "title": "D3D12 user-mode DDI",
            "build": "0122",
            "header": {"wdk": "10.0.28000.0"},
            "groups": [
                {"name": "Device core", "struct": "D3D12DDI_DEVICE_FUNCS_CORE_0088",
                 "slots": [s("pfnDevA", True), s("pfnDevB", True)]},
                {"name": "Command list", "struct": "D3D12DDI_COMMAND_LIST_FUNCS_3D_0092",
                 "slots": [s("pfnCmdA", True), s("pfnCmdB", False, func="FailSafe"),
                           s("pfnOpt", False, cls="optional")]},
            ],
        }
        return kmd, umd

    def test_summary_chart_is_deterministic_and_excludes_zero_applicable_groups(self):
        kmd, _ = self.sample_metrics()
        svg = sm.summary_chart_svg(kmd)
        self.assertEqual(svg, sm.summary_chart_svg(kmd))
        self.assertIn("Kernel-Mode WDDM DDI Coverage", svg)
        self.assertIn("60.0%", svg)
        self.assertIn("6 / 10 required", svg)
        self.assertNotIn("Virtualization", svg)
        self.assertIn("Memory &amp; paging", svg)
        self.assertNotIn("&amp;amp;", svg)

    def test_summary_chart_order_colors_pills_and_footer(self):
        kmd, _ = self.sample_metrics()
        svg = sm.summary_chart_svg(kmd)
        # Sorted by percentage descending: Memory (100%) -> Display (75%) -> Present (50%) -> Recovery (0%)
        self.assertLess(svg.index("Memory &amp; paging"), svg.index("Display"))
        self.assertLess(svg.index("Display"), svg.index("Present"))
        self.assertLess(svg.index("Present"), svg.index("Recovery"))
        # Color thresholds: emerald 100%, cyan >=75%, gold >=50%, amber <50%
        self.assertIn("#4ADE80", svg)
        self.assertIn("#52D6E6", svg)
        self.assertIn("#F2D27A", svg)
        self.assertIn("#E39A3B", svg)
        # Pills and transparency footer
        self.assertIn(">DONE</text>", svg)
        self.assertIn(">-1 left</text>", svg)
        self.assertIn(">-2 left</text>", svg)
        self.assertIn("Raw WDK total: 6/13 (46.2%) - 1 optional, 2 not applicable, 1 newer than WDDM 2.9", svg)

    def test_summary_chart_has_no_forbidden_terms(self):
        kmd, umd = self.sample_metrics()
        for metric in (kmd, umd):
            svg = sm.summary_chart_svg(metric)
            for forbidden in ("MIT", "Radeon", "RDNA", "&amp;amp;", "hack", "bypass", "glue"):
                self.assertNotIn(forbidden, svg)

    def test_status_readme_structure_and_details(self):
        kmd, umd = self.sample_metrics()
        md = sm.status_readme(kmd, umd)
        self.assertIn("| Direct3D 12 UMD | **75.0%** (3 / 4) | 1 slot | 60.0% (3 / 5) |", md)
        self.assertIn("| Kernel-mode WDDM | **60.0%** (6 / 10) | 4 slots | 46.2% (6 / 13) |", md)
        self.assertIn('<img src="d3d12-ddi-summary.svg" width="860"', md)
        self.assertIn('<img src="kmd-ddi-summary.svg" width="860"', md)
        self.assertIn('<img src="d3d12-ddi.svg" width="860"', md)
        self.assertIn('<img src="kmd-ddi.svg" width="860"', md)
        self.assertIn("<details>", md)
        self.assertIn("`pfnCmdB`", md)
        self.assertIn("`DxgkDdiDispD`", md)
        self.assertIn("## Counting rules", md)


if __name__ == "__main__":
    unittest.main()
