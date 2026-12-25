"""Bounded x87 CFG regressions; original generated sources remain untouched."""
from pathlib import Path
import hashlib
import json
import os
import sys
import tempfile
import types
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
import capstone
import x87_locals as x


def body_info(s):
    return dict(c=s.c, p=s.p, depth={f'{a:08X}': v for a, v in s.depth.items() if v},
                calls={f'{a:08X}': list(v) for a, v in s.calls.items() if v != (0, 0)},
                delta=s.delta)


class BoundedTableTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.module = next(m for m in x.manifest() if m['name'] == 'bioshock2')
        cls.module = dict(cls.module, sources=[x.GENERATED / 'bioshock2/functions_0572.c'])
        cls.f = x.parse_functions([cls.module])['sub_112D6DD0']
        cls.decoded = x.load_decoded(cls.module, cls.f.addresses, x.OUT_DIR)
        image = x.Image(x.GENERATED / 'input' / cls.module['file'])
        x.IMAGES[cls.module['name']] = image
        md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
        md.detail = True
        for position, label, last in sorted(cls.f.switch_after, reverse=True):
            address = label if label is not None else cls.decoded[last].address + cls.decoded[last].size
            cls.decoded[address] = x.classify(next(md.disasm(image.code(address), address, 1)))
            if address not in cls.f.addresses:
                cls.f.addresses.insert(position, address)
                cls.f.tags.insert(position, 'switch')
        # Callee interfaces are unchanged by this CFG repair.
        cls.summaries = {name: types.SimpleNamespace(ok=True, known=not row.get('u'), c=row['c'], p=row['p'])
                         for name, row in json.loads(x.X87_JSON.read_text()).items()}
        cls.iat = x.iat_names([cls.module])
        source = cls.module['sources'][0].read_bytes()
        match = next(m for m in x.FUNCTION_START.finditer(source) if m[1] == b'sub_112D6DD0')
        end = x.FUNCTION_END.search(source, match.end())
        cls.text = source[match.start():end.end()]

    def solver(self, mode):
        with patch.dict(os.environ, {'BS2_X87_BOUNDED_TABLES': mode}):
            b = x.build_body(self.f, self.decoded, {self.f.va: self.f.name}, self.iat)
        s = x.analyse_full(self.f.name, b, self.summaries)
        edges = [len(b.succ[i]) for i, d in enumerate(b.insns) if d and d.kind == 'ijmp']
        return b, s, edges

    def test_solver_cfg_and_rewrite(self):
        _, old, edges = self.solver('0')
        self.assertEqual(edges, [38, 34, 4])
        self.assertFalse(old.ok)
        self.assertIn('inconsistent return depth', old.reason)
        _, bounded, edges = self.solver('1')
        self.assertEqual(edges, [4, 30, 4])
        self.assertTrue(bounded.ok, bounded.reason)
        self.assertEqual((bounded.c, bounded.p), (0, 0))
        plan = types.SimpleNamespace(info={self.f.name: body_info(bounded)}, stats=x.Counter())
        output = x.apply_x87(self.text, plan)
        self.assertNotEqual(output, self.text)
        self.assertIn(b'double _x87s0', output)

    def test_switch_off_preserves_original_output(self):
        _, old, _ = self.solver('0')
        self.assertFalse(old.ok)
        plan = types.SimpleNamespace(info={}, stats=x.Counter())
        self.assertEqual(x.apply_x87(self.text, plan), self.text)
        with patch.dict(os.environ, {}, clear=True):
            self.assertTrue(x.bounded_tables_enabled())

    def synthetic(self, declared=False, bypass=False, unknown=False, bad_hash=False, first=0,
                  branch_to_dispatch=False, branch_entry=False, wrong_register=False,
                  jump_bytes=None):
        # cmp eax,1; ja ret; jmp [eax*4+0x2000]; ret; fld1; ret
        raw = bytes.fromhex('83f8017707ff248500200000c3d9e8c3')
        if wrong_register:
            raw = bytes.fromhex('83f901') + raw[3:]  # cmp ecx,1 cannot bound eax
        if jump_bytes is not None:
            raw = raw[:5] + bytes.fromhex(jump_bytes) + raw[12:]
        image = types.SimpleNamespace(base=0x1000, data=raw + b'\0' * (0x1000 - len(raw)) +
                                      (0x100C).to_bytes(4, 'little') + (0x100D).to_bytes(4, 'little') +
                                      (0x100C).to_bytes(4, 'little') + b'\0' * 4)
        image.code = lambda address: image.data[address - image.base:address - image.base + 16]
        x.IMAGES['test-table'] = image
        module = dict(name='test-table')
        if declared:
            table = image.data[0x1000 + first * 4:0x1000 + (first + 2) * 4]
            module['jump_tables'] = [dict(address='0x2000', first_index=first, count=2,
                                         sha256='bad' if bad_hash else hashlib.sha256(table).hexdigest())]
        md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
        md.detail = True
        decoded = {i.address: x.classify(i) for i in md.disasm(raw, 0x1000)}
        if jump_bytes is not None:
            # Exercise operand validation even with stale decoded metadata.
            decoded[0x1005].table = 0x2000
        f = x.Function('sub_00001000', 0x1000, module, 'test.c')
        if branch_entry:
            f.va = 0x1003
        f.addresses = list(decoded)
        f.tags = ['op'] * len(decoded)
        if unknown:
            decoded[0x1003].mnemonic = 'jne'
        if branch_to_dispatch:
            decoded[0x1003].target = 0x1005
        if bypass:
            # A second incoming branch to the dispatch invalidates the proof.
            decoded[0x100C].kind = 'jmp'
            decoded[0x100C].target = 0x1005
        with patch.dict(os.environ, {'BS2_X87_BOUNDED_TABLES': '1' if declared else '0'}):
            old = x.build_body(f, decoded, {}, {})
        with patch.dict(os.environ, {'BS2_X87_BOUNDED_TABLES': '1'}):
            new = x.build_body(f, decoded, {}, {})
        return old, new

    def test_unknown_bounds_fallback_and_bypass(self):
        for kwargs in [dict(unknown=True), dict(bypass=True), dict(branch_to_dispatch=True),
                       dict(branch_entry=True), dict(wrong_register=True)]:
            old, new = self.synthetic(**kwargs)
            self.assertEqual(old.succ, new.succ)
            self.assertEqual(old.exit, new.exit)

    def test_declared_hash_and_nonzero_first_index(self):
        _, new = self.synthetic(declared=True, unknown=True, first=1)
        self.assertEqual(len(new.succ[2]), 2)
        with self.assertRaisesRegex(ValueError, 'SHA-256 mismatch'):
            self.synthetic(declared=True, bad_hash=True)

    def test_adjacent_table_and_cache_key(self):
        # The third adjacent entry belongs to a different table.
        old, new = self.synthetic()
        self.assertEqual(len(old.succ[2]), 3)
        self.assertEqual(len(new.succ[2]), 2)
        import build_android as build
        _, bounded, _ = self.solver('1')
        plan = types.SimpleNamespace(info={self.f.name: body_info(bounded)}, stats=x.Counter())
        output = x.apply_x87(self.text, plan)
        for base in (b'current headers', b'legacy headers'):
            self.assertNotEqual(build.object_cache_key(base, self.text, ['-O2']),
                                build.object_cache_key(base, output, ['-O2']))



    def test_recovered_dispatch_requires_exact_operand(self):
        for jump in ('ff244500200000',   # [eax*2 + 0x2000]
                     'ffa48300200000',   # [ebx + eax*4 + 0x2000]
                     'ff248504200000'):  # [eax*4 + 0x2004], metadata says 0x2000
            with self.subTest(jump=jump):
                old, new = self.synthetic(jump_bytes=jump)
                self.assertEqual(len(old.succ[2]), 3)
                self.assertEqual(old.succ, new.succ)
                self.assertEqual(old.exit, new.exit)

    def test_declared_negative_slot_bypasses_second_guard(self):
        # The negative slot of table 0x2000 jumps directly to dispatch 0x1011.
        # Its ecx value was never checked by cmp ecx,0 at 0x100C.
        raw = bytes.fromhex('83f8007713ff24850020000083f9007707ff248d00300000c3d9e8c3')
        data = bytearray(0x2010)
        data[:len(raw)] = raw
        for address, target in ((0x1FFC, 0x1011), (0x2000, 0x100C),
                                (0x3000, 0x1018), (0x3004, 0x1019)):
            data[address - 0x1000:address - 0x1000 + 4] = target.to_bytes(4, 'little')
        image = types.SimpleNamespace(base=0x1000, data=bytes(data))
        image.code = lambda address: image.data[address - image.base:address - image.base + 16]
        module = dict(name='negative-table', jump_tables=[dict(
            address='0x2000', first_index=-1, count=2,
            sha256=hashlib.sha256(data[0xFFC:0x1004]).hexdigest())])
        md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
        md.detail = True
        decoded = {i.address: x.classify(i) for i in md.disasm(raw, 0x1000)}
        f = x.Function('sub_00001000', 0x1000, module, 'test.c')
        with patch.dict(x.IMAGES, {module['name']: image}):
            # Also check a declared dispatch encountered after the guarded one.
            for declared_last in (False, True):
                with self.subTest(declared_last=declared_last):
                    f.addresses = list(decoded)
                    if declared_last:
                        f.addresses.remove(0x1005)
                        f.addresses.append(0x1005)
                    f.tags = ['op'] * len(f.addresses)
                    with patch.dict(os.environ, {'BS2_X87_BOUNDED_TABLES': '0'}):
                        old = x.build_body(f, decoded, {}, {})
                    with patch.dict(os.environ, {'BS2_X87_BOUNDED_TABLES': '1'}):
                        new = x.build_body(f, decoded, {}, {})
                    first, second = (f.addresses.index(a) for a in (0x1005, 0x1011))
                    self.assertEqual({f.addresses[i] for i in new.succ[first]}, {0x1011, 0x100C})
                    self.assertEqual(new.succ[second], old.succ[second])
                    self.assertEqual({f.addresses[i] for i in new.succ[second]}, {0x1018, 0x1019})
                    self.assertEqual(new.exit[second], old.exit[second])

    def test_stamp_rejects_opposite_mode_plan(self):
        import build_android as build
        _, disabled, _ = self.solver('0')
        _, enabled, _ = self.solver('1')
        self.assertFalse(disabled.ok)
        enabled_info = {self.f.name: body_info(enabled)}
        with tempfile.TemporaryDirectory() as folder:
            temp = Path(folder)
            generated = temp / 'generated'
            generated.mkdir()
            source = generated / 'test.c'
            source.write_bytes(self.text)
            plan_path = temp / 'x87.json'
            stamp = temp / 'x87.stamp'

            def analyse():
                info = enabled_info if x.bounded_tables_enabled() else {}
                plan_path.write_text(json.dumps(info))

            with patch.object(x, 'OUT_DIR', temp), patch.object(x, 'X87_JSON', plan_path), \
                    patch.object(x, 'analyse', side_effect=analyse) as analysis, \
                    patch.object(build, 'x87_analysis_input', side_effect=lambda *args: (
                        'enabled-input' if x.bounded_tables_enabled() else 'disabled-input')):
                with patch.dict(os.environ, {'BS2_X87_BOUNDED_TABLES': '0'}):
                    mapping, receipt = build.x87_sources(generated, [source], temp / 'rewritten')
                    self.assertEqual(mapping, {})
                    self.assertEqual(analysis.call_count, 1)
                    # Standalone enabled analysis overwrites only the cached plan.
                    plan_path.write_text(json.dumps(enabled_info))
                    self.assertNotEqual(x.apply_x87(self.text, x.Plan(plan_path)), self.text)
                    mapping, receipt = build.x87_sources(generated, [source], temp / 'rewritten')
                    self.assertEqual(analysis.call_count, 2)
                    self.assertEqual(mapping, {})
                    self.assertEqual(x.apply_x87(self.text, x.Plan(plan_path)), self.text)
                    self.assertEqual(stamp.read_text().split(),
                                     [receipt['inputs_sha256'], receipt['plan_sha256']])
                    build.x87_sources(generated, [source], temp / 'rewritten')
                    self.assertEqual(analysis.call_count, 2)  # Authenticated warm reuse.
                    stamp.write_text(receipt['inputs_sha256'] + '\n')
                    build.x87_sources(generated, [source], temp / 'rewritten')
                    self.assertEqual(analysis.call_count, 3)  # Old one-digest stamps expire.
                with patch.dict(os.environ, {'BS2_X87_BOUNDED_TABLES': '1'}):
                    mapping, receipt = build.x87_sources(generated, [source], temp / 'rewritten')
                    self.assertEqual(analysis.call_count, 4)
                    self.assertEqual(mapping[source].read_bytes(),
                                     x.apply_x87(self.text, x.Plan(plan_path)))
                    self.assertNotEqual(mapping[source].read_bytes(), self.text)
                    self.assertTrue(receipt['bounded_tables'])


if __name__ == '__main__':
    unittest.main()
