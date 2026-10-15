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
    "VerificationError": "1d71bca5c1be8cc42933cc1bac888f304d62a8e09cb5b3b4f4f521b6cd1c382a",
    "log_setup": "1639382fcef19e37a92e948251abc617b72deaffe9d01eecd5c1179db558873e",
    "PositivityHeuristic": "5e27b6c729470c9f8759ce4d7e09b17d5c36e8fc10d5858eb10875ce9cc9311d",
    "FinitePolynomialPositivity": "da423b4896d14f3a1ad420ed62925c540213a6b2e68f806f8adf93b0526e7fb3",
    "SingleRationalFunction": "8a794025a94a2b5296a0d3a52cca53ced823e425a72c40dd60d883e716443f0a",
    "RationalFunctionDenomSign": "94662e3d71c73f9f20061b0da18a5a6751a72561bd58ca5413cc67f799d179ad",
    "SumPositivity": "8763ff0c3f52d46b2388bad2607d45f5335bcc4e7b0398c24c68b837eae2f080",
    "IterateTermsHeuristic": "64a42399215a13999fe086b1794aa53cfee0a7262c9395e3d8e44ea8201b5e89",
    "DominantRootHeuristic": "39554d12a734159e07b3a9dbed5bd165610fd6e1db58729944b8143fd8c87045",
    "OrHeuristic": "9ae2898160e8b3501642c53d516786c3dfd5ead5225793b659b4ab66a7bc8e11",
    "AndHeuristic": "dd5640c5bd9b5dffea30dbb165bbc33b79c2e72742f7e8d290c3390e0b446848",
    "NotHeuristic": "b87a5692bb48156dadf596559354e89e9dd487c424cdefa5431424bfd3793dbe",
    "PositivityHeuristics": "87c358b907e2cdeeb5a1623193e5295909f4beb0f526b79044641c87aca4eaeb",
    "_term_generator": "e0bb9b969243158e1b24a8ba04266810588a9063dc6f4989d263c5679b256088",
    "_CoefficientDistribution._mult_term_generator":
        "7c8a5daa849ac502be4aa1db0e96e0452fafbcaca589147a8aa6fc1ce66d12f6",
}


class PositivitySourceTests(unittest.TestCase):
    def test_source_blocks_are_unchanged(self):
        source = SOURCE.read_bytes()
        lines = source.splitlines(keepends=True)
        nodes = {}
        for node in ast.parse(source).body:
            if isinstance(node, (ast.ClassDef, ast.FunctionDef)):
                nodes[node.name] = node
            if isinstance(node, ast.ClassDef):
                for member in node.body:
                    if isinstance(member, ast.FunctionDef):
                        nodes[f"{node.name}.{member.name}"] = member
        annotated = {
            name for name, node in nodes.items()
            if node.lineno > 1
            and lines[node.lineno - 2].lstrip().startswith(b"# SHA-256 of the source block:")
        }
        self.assertEqual(annotated, set(SOURCE_HASHES))
        for name, expected in SOURCE_HASHES.items():
            with self.subTest(source_block=name):
                node = nodes[name]
                block = b"".join(lines[node.lineno - 1:node.end_lineno])
                self.assertEqual(hashlib.sha256(block).hexdigest(), expected)
                self.assertEqual(
                    lines[node.lineno - 2].strip(),
                    b"# SHA-256 of the source block: " + expected.encode("ascii"),
                )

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

    def test_conversion_failure_precedes_positivity(self):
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
