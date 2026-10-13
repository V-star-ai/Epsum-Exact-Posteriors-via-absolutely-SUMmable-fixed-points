"""Check the copied Prodigy blocks and representative heuristic decisions."""

import ast
import hashlib
import importlib.util
import os
from pathlib import Path
import tempfile
import sys
import unittest


sys.dont_write_bytecode = True

SOURCE = Path(__file__).resolve().parents[2] / "baseline" / "src" / "positivity.py"
SOURCE_HASHES = {
    "HeuristicsError": "1ad0f0984cdfc1ad8687bb7eae6478d2fedca54c54fe5a74d9aa4ebfea629cfb",
    "log_setup": "1639382fcef19e37a92e948251abc617b72deaffe9d01eecd5c1179db558873e",
    "PositivityHeuristic": "5e27b6c729470c9f8759ce4d7e09b17d5c36e8fc10d5858eb10875ce9cc9311d",
    "FinitePolynomialPositivity": "da423b4896d14f3a1ad420ed62925c540213a6b2e68f806f8adf93b0526e7fb3",
    "SingleRationalFunction": "8a794025a94a2b5296a0d3a52cca53ced823e425a72c40dd60d883e716443f0a",
}


class PositivitySourceTests(unittest.TestCase):
    def test_source_blocks_are_unchanged(self):
        source = SOURCE.read_text()
        lines = source.splitlines(keepends=True)
        nodes = {
            node.name: node
            for node in ast.parse(source).body
            if isinstance(node, (ast.ClassDef, ast.FunctionDef))
        }
        for name, expected in SOURCE_HASHES.items():
            with self.subTest(source_block=name):
                node = nodes[name]
                block = "".join(lines[node.lineno - 1:node.end_lineno])
                self.assertEqual(hashlib.sha256(block.encode()).hexdigest(), expected)

    @classmethod
    def setUpClass(cls):
        spec = importlib.util.spec_from_file_location("prodigy_positivity", SOURCE)
        cls.module = importlib.util.module_from_spec(spec)
        # The adapter must keep the working directory free of logging files.
        cwd = Path.cwd()
        with tempfile.TemporaryDirectory() as directory:
            try:
                os.chdir(directory)
                spec.loader.exec_module(cls.module)
                if list(Path(directory).iterdir()):
                    raise AssertionError("Import created a logging file in the working directory.")
            finally:
                os.chdir(cwd)

    def test_representative_decisions(self):
        cases = [
            ("0", False),
            ("1", True),
            ("-1", False),
            ("1+X+2*Y**3", True),
            ("X-Y", False),
            ("1/(2-X-Y)", True),
            ("-1/(-2+X+Y)", True),
            ("(X+Y)/(2-X-Y)", True),
            ("1/(1-X*Y)", True),
            ("1/(1-X+Y)", None),
            ("(1-X)/(1-Y)", None),
            ("1/(1-2*X+X**2)", None),
            ("1/(1+X**2)", None),
        ]
        heuristic = self.module.SingleRationalFunction()
        for expression, expected in cases:
            with self.subTest(expression=expression):
                self.assertIs(heuristic.is_positive(expression), expected)

    def test_protocol_normalization_and_failures(self):
        heuristic = self.module.SingleRationalFunction()
        cases = [
            ("(X**2-1)/(X-1)", "accepted", "true"),
            ("0", "unknown", "false"),
            ("1/(1+X**2)", "unknown", "none"),

        ]
        for expression, decision, raw_result in cases:
            with self.subTest(expression=expression):
                response = self.module._check(self.module._prepare({"expression": expression}), heuristic)
                self.assertEqual(response["decision"], decision)
                self.assertEqual(response["raw_result"], raw_result)
                self.assertGreaterEqual(response["seconds"], 0)

    def test_conversion_failure_precedes_certification(self):
        with self.assertRaises(ValueError):
            self.module._prepare({"expression": "RootOf([1,0,0,0,1],1)"})

    def test_exact_algebraic_coefficients(self):
        root = self.module._epsum_root([-2, 0, 1], 2)
        self.assertTrue((root - self.module.sympy.sqrt(2)).equals(0))
        self.assertTrue(self.module._epsum_root([-2, 0, 1], 1).is_negative)
        for expression in [
            "RootOf([-2,0,1],2)/(2-X)",
            "RootOf([-1,-1,0,0,0,1],1)/(2-X)",
        ]:
            with self.subTest(expression=expression):
                response = self.module._check(
                    self.module._prepare({"expression": expression}),
                    self.module.SingleRationalFunction())
                self.assertEqual(response["decision"], "accepted")

    def test_unsupported_input_is_not_accepted(self):
        heuristic = self.module.SingleRationalFunction()
        for expression in ["sin(X)", "1+1/(1-X)"]:
            with self.subTest(expression=expression):
                with self.assertRaises(self.module.HeuristicsError):
                    heuristic.is_positive(expression)


if __name__ == "__main__":
    unittest.main()
