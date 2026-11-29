"""Check the source distribution, published result tables and local links."""
import argparse
import ast
import csv
import hashlib
import json
from pathlib import Path
import re
import statistics
import subprocess


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def check_sources(root, hashes, timed_equivalence):
    for name, expected in hashes.items():
        actual = digest(root / name)
        if actual == expected:
            continue
        # Preserve historical results when rebuilds produce identical binaries.
        equivalent = timed_equivalence.get(name, {})
        assert equivalent.get('archived_sha256') == expected, name
        assert equivalent['current_sha256'] == actual, name


def check_ffn(root):
    from run_vdot_followup import KERNELS

    data = root / 'docs/data'
    receipt = json.loads((data / '前馈子层验证.json').read_text())
    rebuild = json.loads((data / '前馈融合验证.json').read_text())['default_workload_rebuild']
    assert rebuild['input_sha256'] == receipt['inputs']['input_sha256']
    fixture_generator = 'scripts/stories_ffn.py'
    check_sources(root, receipt['source_sha256'], {fixture_generator: rebuild['sources'][fixture_generator]})
    source = data / '前馈子层周期.csv'
    assert digest(source) == receipt['cycles_sha256']
    samples = {}
    with source.open() as stream:
        for row in csv.DictReader(stream):
            samples.setdefault(row['kernel'], []).append((int(row['repeat']), int(row['cycles'])))
    assert set(samples) == set(receipt['runs']) == set(KERNELS['packed'])
    for name, rows in samples.items():
        assert sorted(repeat for repeat, _ in rows) == list(range(1, 6)), name
        cycles = [count for _, count in rows]
        run = receipt['runs'][name]
        assert min(cycles) > 0 and statistics.median(cycles) == run['median_cycles']
        assert [min(cycles), max(cycles)] == run['cycle_range']
        assert run['rtl_exit'] == run['nemu_exit'] == 0 and run['difftest']
        assert run['self_check'] == receipt['self_check'] and run['core'] == receipt['core']
    baseline = min((name for name in samples if name != 'vdot4.acc'),
                   key=lambda name: receipt['runs'][name]['median_cycles'])
    assert baseline == receipt['fastest_rvv']
    assert receipt['speedup'] == receipt['runs'][baseline]['median_cycles'] / receipt['runs']['vdot4.acc']['median_cycles']
    screen = receipt['terminal_screenshot']
    assert digest(root / screen['file']) == screen['sha256']
    for name in ('vdot4.acc', 'rvv_unit_stride'):
        assert screen['source_log_sha256'][name + '.log'] == receipt['runs'][name]['rtl_log_sha256']

    equivalent = receipt['timed_objects']['sources']
    assert set(equivalent) == {'examples/gemv_int4.S', 'examples/gemv_segmented.S'}
    for name, record in equivalent.items():
        assert record['current_sha256'] == receipt['source_sha256'][name]
        assert set(record['object_sha256']) == {'1', '4', '8'}
        assert all(re.fullmatch(r'[a-f0-9]{64}', value) for value in record['object_sha256'].values())
    return equivalent, sum(map(len, samples.values()))


def check_fused_ffn(root, vector_dot, packed_extension):
    from run_vdot_followup import CHECKPOINT_SHA256

    data = root / 'docs/data'
    receipt = json.loads((data / '前馈融合验证.json').read_text())
    equivalence = receipt['default_workload_rebuild']
    assert equivalence['input_sha256'] == receipt['ffn']['input_sha256']
    assert equivalence['test_bin_sha256'] == {
        name: run['sha256']['test.bin'] for name, run in receipt['runs'].items()
    }
    check_sources(root, receipt['source_sha256'], equivalence['sources'])
    assert receipt['ffn']['checkpoint_sha256'] == CHECKPOINT_SHA256
    assert receipt['ffn']['group_dots'] == 1072
    assert receipt['model']['name'] == 'MinimalConfig'
    cycles = data / '前馈融合周期.csv'
    assert digest(cycles) == receipt['cycles_sha256']
    samples = {}
    with cycles.open() as stream:
        for row in csv.DictReader(stream):
            samples.setdefault(row['implementation'], []).append((int(row['repeat']), int(row['cycles'])))
    assert set(samples) == set(receipt['runs']) == {'previous_vdot4', 'fused_rvv', 'fused_vdot4'}
    for name, rows in samples.items():
        assert sorted(repeat for repeat, _ in rows) == list(range(1, 6)), name
        values = [value for _, value in rows]
        run = receipt['runs'][name]
        assert min(values) > 0 and statistics.median(values) == run['median_cycles']
        assert [min(values), max(values)] == run['minmax']
        assert run['rtl_exit'] == run['nemu_exit'] == 0 and run['difftest']
        assert run['check'] == 'FFN_PASS,64,172,3974066088'
        assert vector_dot['tested']['XiangShan'].startswith(run['core'])
    screen = receipt['terminal_screenshot']
    assert digest(root / screen['file']) == screen['sha256']
    for name, log in (('previous_vdot4', 'previous.log'), ('fused_rvv', 'rvv.log'), ('fused_vdot4', 'vdot.log')):
        assert screen['source_log_sha256'][log] == receipt['runs'][name]['sha256']['rtl.log']

    packed = receipt['packed_projection']
    check_sources(root, packed['source_sha256'], packed['current_workload_rebuild'])
    assert packed['rtl_configuration'] == 'MinimalConfig'
    assert packed['rtl_dirty'] == 0 and packed['rtl_and_nemu_passed']
    assert packed['fixture']['checkpoint_sha256'] == CHECKPOINT_SHA256
    assert packed['fixture']['group_dots'] == receipt['ffn']['group_dots']
    runs = {run['case']: run for run in packed['results']}
    assert len(runs) == len(packed['results']) == 5
    assert set(runs) == {'baseline', 'first', 'high', 'both', 'rvv'}
    assert packed['rebuilt_binary_sha256'] == {name: run['binary_sha256'] for name, run in runs.items()}
    for name, run in runs.items():
        assert packed_extension['build_source']['XiangShan'].startswith(run['core']), name
        assert run['marker'] == 'FFN_PASS,64,172,3974066088'
        values = run['cycles']
        assert len(values) == 5 and min(values) > 0 and statistics.median(values) == run['median']
    assert runs['baseline']['binary_sha256'] == receipt['runs']['fused_vdot4']['sha256']['test.bin']
    assert runs['rvv']['binary_sha256'] == receipt['runs']['fused_rvv']['sha256']['test.bin']
    return sum(map(len, samples.values())), sum(len(run['cycles']) for run in runs.values())


def check_vector_dot(root, extension, timed_equivalence):
    from run_vector_dot import summarize

    for path, expected in extension['patches'].items():
        assert digest(root / path) == expected, path
    receipt = json.loads((root / 'docs/data/向量点积扩展.json').read_text())
    assert receipt['status'] == 'passed' and receipt['difftest']
    assert extension['tested']['XiangShan'].startswith(receipt['core'])
    assert receipt['reference'] == extension['tested']['NEMU']
    check_sources(root, receipt['source_sha256'], timed_equivalence)
    tests = receipt['tests']
    assert all(test['core'] == receipt['core'] and test['rtl_exit'] == test['nemu_exit'] == 0 for test in tests)
    assert sum(test.get('random_inputs', 0) for test in tests) == 1000
    assert sum(test.get('cases', 0) for test in tests) == 5005
    assert sum(test.get('illegal_cases', 0) for test in tests) == 8
    assert sum(test.get('operations', 0) for test in tests) == 264
    assert sum(test.get('directed_runs', 0) for test in tests) == 8
    csv_path = root / 'docs/data/打包权重点积周期.csv'
    assert digest(csv_path) == receipt['cycles_sha256']
    with csv_path.open() as stream:
        samples = [tuple(map(int, row)) for row in list(csv.reader(stream))[1:]]
    assert len(samples) == receipt['performance_samples'] == 180
    assert summarize(samples) == receipt['comparisons']
    assert receipt['waveform']['latency_cycles'] == 2
    assert receipt['waveform']['old_slots'] == [16, 32]
    assert receipt['waveform']['new_slots'] == [12, 36]
    for picture in receipt['screenshots']:
        assert digest(root / picture['file']) == picture['sha256'], picture['file']
    assert receipt['fu_mapping']['same_external_ports']
    return len(samples)


def check_dot_extensions(root, manifest):
    receipt = json.loads((root / 'docs/data/向量点积扩展.json').read_text())
    packed = receipt['packed_projection_extension']
    grouped = receipt['grouped_extension']
    assert packed['build_source'] == manifest['int4-init-high']['build_source']
    assert grouped['build_source'] == manifest['grouped']['build_source']
    check_sources(root, packed['software_sha256'], {})
    check_sources(root, grouped['software_sha256'], {})
    row = packed['result']
    assert packed['build_source']['XiangShan'].startswith(row['core'])
    assert row['self_check'] == 'W4A8_FAST_PASS cases=390 faults=6 failure=0'
    cases = {row['case']: row for row in grouped['results']}
    assert len(cases) == len(grouped['results']) == 8
    for shape in range(8):
        row = cases[f'grouped-{shape}']
        assert grouped['build_source']['XiangShan'].startswith(row['core'])
        assert row['self_check'] == f'VDOT_GROUPED_PASS cases=36 faults={5 if shape == 0 else 0}'
    regression = grouped['regression']
    check_sources(root, regression['source_sha256'], {})
    assert regression['packed_steps']['self_check'] == packed['result']['self_check']
    assert regression['packed_steps']['sha256']['test.bin'] == packed['result']['sha256']['test.bin']
    for parent in (*packed['parent_comparison'].values(), grouped['parent']):
        assert parent['harness_sha256'] == digest(root / 'verification/vdot_parent.cpp')
        assert [row['exit_status'] for row in parent['results']] == [0, 0] + [1] * 11


def check_full_group(root, extension):
    data = root / 'docs/data'
    projection = json.loads((data / '前馈融合验证.json').read_text())['full_group_projection']
    dot = json.loads((data / '向量点积扩展.json').read_text())['full_group_extension']
    assert projection['build_source'] == dot['build_source'] == extension['build_source']
    assert projection['rtl_config'] == 'MinimalConfig'
    assert dot['difftest']['emu_sha256'] == projection['artifacts']['emu']

    check_sources(root, projection['source_sha256'], {})
    check_sources(root, dot['difftest']['software_sha256'], {})
    compatibility = dot['compatibility']
    check_sources(root, compatibility['grouped_software_sha256'], {})
    check_sources(root, compatibility['regression_source_sha256'], {})
    [result] = dot['difftest']['results']
    assert result['self_check'] == 'W4A8_GROUP_PASS cases=408 faults=6 failure=0'
    assert len(compatibility['grouped']) == 8 and len(compatibility['rvv_and_fixed']) == 4
    for run in [result, *compatibility['grouped'], *compatibility['rvv_and_fixed']]:
        assert extension['build_source']['XiangShan'].startswith(run['core'])
    parent = dot['parent']
    assert parent['harness_sha256'] == digest(root / 'verification/vdot_parent.cpp')
    assert [run['exit_status'] for run in parent['results']] == [0, 0] + [1] * 11

    wave = dot['waveform']
    assert wave['probe_sha256'] == digest(root / 'verification/vdot4_full_group_wave.cpp')
    assert wave['latency_cycles'] == 2 and wave['result'] == 32768
    assert wave['term_pair'] == 2048 and wave['lane_sums'] == [16384, 16384]
    terminal = projection['terminal_screenshot']
    for figure in (wave, terminal):
        assert digest(root / figure['file']) == figure['sha256']
    assert sorted(terminal['source_log_sha256'].values()) == sorted(
        projection['inputs']['1']['runs'][mode]['sha256']['rtl.log']
        for mode in ('both', 'full-group', 'rvv'))

    expected = {'1': {'baseline', 'first', 'high', 'both', 'full-group', 'rvv'},
                '2': {'both', 'full-group'}, '127': {'both', 'full-group'}}
    assert projection['inputs'].keys() == expected.keys()
    count = 0
    for token, entry in projection['inputs'].items():
        assert entry['fixture']['token'] == int(token) and entry['fixture']['group_dots'] == 1072
        assert entry['runs'].keys() == expected[token]
        assert len({run['self_check'] for run in entry['runs'].values()}) == 1
        for run in entry['runs'].values():
            assert extension['build_source']['XiangShan'].startswith(run['core'])
            [measurement] = run['measurements']
            values = measurement['cycles']
            assert len(values) == 5 and min(values) > 0
            assert run['median_cycles'] == statistics.median(values)
            assert run['cycle_range'] == [min(values), max(values)]
            count += len(values)
    return count


def check_followup(root, extension, timed_equivalence):
    from run_vdot_followup import CHECKPOINT_SHA256, KERNELS, configurations

    data = root / 'docs/data'
    receipt = json.loads((data / '补充实验结果.json').read_text())
    assert receipt['xiangshan_commit'] == extension['tested']['XiangShan']
    assert receipt['nemu_commit'] == extension['tested']['NEMU']
    check_sources(root, receipt['sources'], timed_equivalence)
    count_file = data / '补充实验周期.csv'
    assert digest(count_file) == receipt['cycles_sha256']
    groups = {}
    with count_file.open() as stream:
        for row in csv.DictReader(stream):
            key = row['suite'], row['case'], row['variant']
            groups.setdefault(key, []).append((int(row['repeat']), int(row['cycles'])))

    expected = set()
    for name in KERNELS:
        suite = receipt['suites'][name]
        assert suite['difftest'] and receipt['xiangshan_commit'].startswith(suite['core'])
        assert all(suite['artifacts'][key] == receipt['artifacts'][key] for key in receipt['artifacts'])
        configs = {c[0]: c[1:] for c in configurations(name)}
        assert {case['case'] for case in suite['cases']} == set(configs)
        assert len(suite['cases']) == len(configs)
        for case in suite['cases']:
            label, core = case['case'], case['core']
            m, k, edge, variant = configs[label]
            assert (case['m'], case['k'], case['edge']) == (m, k, edge) and core == suite['core']
            if name == 'layer':
                assert suite['artifacts']['checkpoint'] == CHECKPOINT_SHA256
                assert case['pass'] == f'LINEAR_PASS,{m},{k},{(k + 31) // 32}'
                assert case['variant'] == KERNELS['packed'][variant]
                assert case['fp32_outputs'] == m and case['group_dots'] == m * ((k + 31) // 32)
            if edge:
                assert case['pass'] == 'PACKED_PASS' and label not in suite['median_cycles']
                continue
            medians = suite['median_cycles'][label]
            assert set(medians) == set(KERNELS[name])
            for kind in KERNELS[name]:
                key = name, label, kind
                repeats = 1 if name == 'layer' and kind in ('pack', 'complete') else 5
                values = groups[key]
                assert sorted(r for r, _ in values) == list(range(1, repeats + 1)), key
                assert min(c for _, c in values) > 0 and statistics.median(c for _, c in values) == medians[kind], key
                expected.add(key)
    assert set(groups) == expected

    phases = receipt['retirement']['phases']
    assert phases['k'] == 512 and set(phases['variants']) == set(KERNELS['long'])
    for variant, series in phases['variants'].items():
        assert len(series['runs']) == 5
        for run in series['runs']:
            assert run['loop_iterations'] == 16
            assert run['start_cycle'] < run['first_load_cycle'] < run['last_backedge_cycle'] < run['end_cycle']
            assert run['setup'] + run['loop'] + run['finish'] == run['end_cycle'] - run['start_cycle']
            assert run['vector_loads'] == (128 if variant in ('vdot', 'vdot.acc', 'rvv_chunk_reduce') else 64)
        for kind in ('setup', 'loop', 'finish'):
            assert series['median'][kind] == statistics.median(run[kind] for run in series['runs'])
    exu = receipt['execution_unit']
    assert exu['top'] == 'ExeUnit_13' and exu['integrated_writeback_ready'] == 1
    assert exu['redirect'] == {'accepted': 13, 'killed_in_flight': 3, 'written': 10, 'latency': 2}
    assert exu['out_of_contract_stall']['held_next'] == exu['out_of_contract_stall']['replay'] == 0
    for picture in receipt['screenshots']:
        assert digest(root / picture['file']) == picture['sha256'], picture['file']
    assert len(receipt['screenshots']) == len({picture['file'] for picture in receipt['screenshots']}) == 3
    return sum(map(len, groups.values()))


def check(root):
    manifest = json.loads((root / 'configs/source-manifest.json').read_text())
    for group in ('patches', 'sources', 'rtl', 'baseline', 'comparison_rtl'):
        for name, expected in manifest[group].items():
            assert digest(root / name) == expected, name
    source_key = 'src/main/scala/xiangshan/backend/fu/vector/Vdot.scala'
    assert digest(root / 'src/Vdot.scala') == manifest['patched_sources']['XiangShan'][source_key]
    rtl = json.loads((root / 'rtl/provenance.json').read_text())
    assert rtl['build_status'] == 'completed' and rtl['xiangshan_head'] == manifest['tested']['XiangShan']
    for item in rtl['modules']:
        assert digest(root / 'rtl' / item['file']) == item['sha256'], item['file']

    summary = json.loads((root / 'docs/data/验证摘要.json').read_text())
    assert summary['status'] == 'passed' and summary['basic_cases'] == 6
    assert summary['core_commit'] == manifest['tested']['XiangShan']
    assert summary['random_input_groups'] == 1000 and summary['exception_cases'] == 48
    assert summary['fault_original_exit_codes'] == [0, 1, 0]
    basic_run = summary['stage2_basic']
    assert basic_run['status'] == 'passed' and basic_run['scope'] == 'rtl_nemu_difftest'
    assert basic_run['case_count'] == 6 and basic_run['raw_exit_status'] == 0
    assert basic_run['core_commit'] == manifest['tested']['XiangShan'] and basic_run['core_dirty'] == 0
    assert digest(root / basic_run['program']['file']) == basic_run['program']['sha256']
    terminal = basic_run['terminal_screenshot']
    assert terminal['displayed_cases_match_raw_log'] and terminal['case_count'] == 6
    assert terminal['test_exit_status'] == 0 and terminal['difftest_enabled']
    assert terminal['image_generation_used'] is False
    assert digest(root / terminal['file']) == terminal['sha256']
    wave = summary['current_vdot_waveform']
    assert wave['status'] == 'passed' and wave['core_dirty'] == 0
    assert wave['core_commit'] == manifest['tested']['XiangShan']
    assert wave['reference_commit'] == manifest['tested']['NEMU_corrected']
    assert wave['whole_core_rtl_byte_identical_to_performance_model']
    assert wave['performance_emulator_unchanged']
    assert digest(root / wave['probe_program']['file']) == wave['probe_program']['sha256']
    for name, expected in wave['analysis_scripts_sha256'].items():
        assert digest(root / name) == expected, name
    assert wave['rtl'] == manifest['rtl']
    probes = {p['instruction']: p for p in wave['probes']}
    assert set(probes) == {'vdot.vv', 'vdot.acc'}
    for name, expected in [('vdot.vv', 8), ('vdot.acc', 0x12345680)]:
        probe = probes[name]
        assert int(probe['result_hex'], 16) == expected
        assert probe['input_to_output_cycles'] == 2
        interfaces = probe['interfaces']
        assert interfaces['fu_output']['edge'] - interfaces['fu_input']['edge'] == 2
        assert interfaces['writeback']['edge'] == interfaces['physical_register_write']['edge'] == interfaces['fu_output']['edge']
        assert interfaces['commit']['edge'] >= interfaces['fu_output']['edge']
    assert int(probes['vdot.acc']['source_values_hex']['src2'], 16) & 0xffffffff == 0x12345678
    views = set()
    for screen in wave['screenshots']:
        assert screen['cursor_values_verified_from_raw_fst']
        assert digest(root / screen['file']) == screen['sha256'], screen['file']
        event = {'input': 'fu_input', 'output': 'fu_output', 'commit': 'commit'}[screen['view']]
        assert screen['marker_tick'] + 1 == probes[screen['instruction']]['interfaces'][event]['tick']
        views.add((screen['instruction'], screen['view']))
    assert len(wave['screenshots']) == len(views) == 6
    review = summary['stage3_review']
    assert review['status'] == 'passed'
    assert review['core_commit'] == manifest['tested']['XiangShan']
    assert review['reference_commit'] == manifest['tested']['NEMU_corrected']
    assert review['validation_shards_verified'] == 16 and review['benchmark_shards_verified'] == 8
    assert review['fault_exit_statuses'] == [0, 1, 0] and review['performance_samples'] == 180
    for source in ('baseline_program', 'nemu_patch'):
        assert digest(root / review[source]['file']) == review[source]['sha256']
    assert {s['view'] for s in review['terminal_screenshots']} == {'difftest', 'performance'}
    for screen in review['terminal_screenshots']:
        assert screen['visual_review'] == 'passed'
        assert digest(root / screen['file']) == screen['sha256']
    plot = review['plot']
    assert digest(root / plot['file']) == plot['sha256']
    for path, expected in plot['source_csvs'].items():
        assert digest(root / path) == expected
    paired = review['paired_baseline_waveform']
    assert paired['status'] == 'passed' and paired['core_dirty'] == 0
    assert paired['core_commit'] == manifest['tested']['XiangShan']
    assert paired['vdot_execution_cycles'] == 2 and paired['rvv_execution_span_cycles'] == 16
    assert paired['observed_span_ratio'] == paired['rvv_execution_span_cycles'] / paired['vdot_execution_cycles']
    assert int(paired['result_hex'], 16) == 131072
    assert paired['reduction_commit_debug_destination_is_internal_first_microop']
    assert digest(root / paired['program']['file']) == paired['program']['sha256']
    for name, expected in paired['analysis_scripts_sha256'].items():
        assert digest(root / name) == expected
    assert len(paired['screenshots']) == 2
    for screen in paired['screenshots']:
        assert screen['raw_fst_values_verified'] and screen['visual_review'] == 'passed'
        assert digest(root / screen['file']) == screen['sha256']
    for filename, count, keys, summaries in [
        ('长点积周期.csv', 60, ('variant', 'k'), summary['long_comparisons']),
        ('累加链周期.csv', 120, ('variant', 'chains', 'rounds'), summary['chain_comparisons']),
    ]:
        with (root / 'docs/data' / filename).open() as stream:
            rows = list(csv.DictReader(stream))
        assert len(rows) == count, filename
        groups = {}
        for row in rows:
            key = tuple(int(row[k]) for k in keys)
            groups.setdefault(key, []).append((int(row['repeat']), int(row['cycles'])))
        assert len(groups) == count // 5
        for values in groups.values():
            assert sorted(x[0] for x in values) == list(range(5)) and min(x[1] for x in values) > 0
        for item in summaries:
            if len(keys) == 2:
                measured = {v: statistics.median(x[1] for x in groups[(v, item['k'])]) for v in range(4)}
                assert measured[3] == item['acc_median']
                assert min(measured[1], measured[2]) == item['selected_rvv_median']
            else:
                measured = {v: statistics.median(x[1] for x in groups[(v, item['chains'], item['rounds'])]) for v in (0, 1)}
                assert measured[0] == item['dot_plus_add_median'] and measured[1] == item['acc_median']
        if len(keys) == 2:
            for item in review['long_comparisons']:
                measured = {v: statistics.median(x[1] for x in groups[(v, item['k'])]) for v in range(4)}
                assert item['selected_rvv_median'] == min(measured[1], measured[2])
                assert abs(item['rvv_over_vdot'] - item['selected_rvv_median'] / measured[0]) < 1e-12
                assert abs(item['rvv_over_acc'] - item['selected_rvv_median'] / measured[3]) < 1e-12
    with (root / 'docs/data/基础测试.csv').open() as stream:
        basic = list(csv.DictReader(stream))
    assert len(basic) == 6
    for row in basic:
        expected = 8 * int(row['a']) * int(row['b'])
        assert int(row['expected']) == int(row['actual']) == expected
        assert int(row['vd_hex'], 16) == (expected & 0xffffffff)

    supplement_path = root / 'docs/data/架构补充验证.json'
    if supplement_path.exists():
        supplement = json.loads(supplement_path.read_text())
        for name, expected in supplement['source_sha256'].items():
            assert digest(root / name) == expected, name
        gemv = supplement['gemv']
        assert gemv['status'] == 'passed' and gemv['hardware_performance']
        assert gemv['samples'] == 180 and gemv['directed_executions'] == 144
        with (root / 'docs/data/GEMV周期.csv').open() as stream:
            samples = list(csv.DictReader(stream))
        assert len(samples) == 180
        medians = {}
        for variant in range(4):
            for m in (1, 4, 8):
                for k in (32, 128, 512):
                    rows = [r for r in samples if (int(r['variant']), int(r['m']), int(r['k'])) == (variant, m, k)]
                    assert {int(r['repeat']) for r in rows} == set(range(5))
                    medians[variant, m, k] = statistics.median(int(r['cycles']) for r in rows)
        for c in gemv['comparisons']:
            m, k = c['m'], c['k']
            baseline = min(medians[1, m, k], medians[2, m, k])
            assert abs(c['rvv_over_acc'] - baseline / medians[3, m, k]) < 1e-12
            assert abs(c['rvv_over_dot_add'] - baseline / medians[0, m, k]) < 1e-12
        isolation = supplement['operand_isolation']
        assert isolation['status'] == 'PASS' and not isolation['power_measured']
        assert not isolation['verification']['full_core_integrated']
        for mode in isolation['modes']:
            assert mode['accepted'] == mode['checked'] + mode['killed']
            for metric in mode['stable_sample_activity'].values():
                expected = (metric['isolated_bit_flips'] / metric['baseline_bit_flips'] - 1) * 100
                assert abs(expected - metric['change_percent']) < 1e-6
        assert supplement['control']['status'] == 'passed'
        assert supplement['control']['core_dirty'] == 0
        control = supplement['control_wave_analysis']
        commits = control['mixed_instruction_commit_counts_in_capture']
        assert sum(commits[name] for name in ('control_dot', 'control_acc', 'control_alias',
                   'control_taken_acc', 'control_taken_dot', 'control_other_acc', 'control_other_dot')) == 200
        assert commits['control_vmul'] + commits['control_vwmacc'] == 80
        assert control['speculative_custom_rob_flush_covered']
        assert not control['custom_execution_stage_flush_covered']
        assert not control['custom_backpressure_covered']

    paths = [root / 'README.md', *(root / 'docs').rglob('*.md'), *(root / 'experiments').rglob('README.md'), *(root / 'rtl').rglob('README.md')]
    for path in paths:
        for target in re.findall(r'\]\(([^)]+)\)', path.read_text()):
            if '://' not in target and not target.startswith('#'):
                assert (path.parent / target.split('#')[0]).is_file(), (str(path.relative_to(root)), target)
    for path in (root / 'scripts').glob('*.py'):
        ast.parse(path.read_text(), filename=str(path))
    timed_equivalence, ffn_samples = check_ffn(root)
    fused_ffn_samples, packed_projection_samples = check_fused_ffn(
        root, manifest['vector_dot'], manifest['dot_extensions']['int4-init-high'])
    vector_dot_samples = check_vector_dot(root, manifest['vector_dot'], timed_equivalence)
    check_dot_extensions(root, manifest['dot_extensions'])
    full_group_samples = check_full_group(root, manifest['dot_extensions']['int4-full-group'])
    followup_samples = check_followup(root, manifest['vector_dot'], timed_equivalence)
    return {'status': 'passed', 'rtl_modules': len(rtl['modules']), 'basic_cases': 6,
            'random_input_groups': 1000, 'performance_samples': 180, 'exception_cases': 48,
            'current_waveform_probes': len(probes), 'current_waveform_screenshots': len(views),
            'supplemental_gemv_samples': 180 if supplement_path.exists() else 0,
            'mixed_control_custom_commits': 200 if supplement_path.exists() else 0,
            'packed_weight_performance_samples': vector_dot_samples,
            'followup_performance_samples': followup_samples,
            'ffn_performance_samples': ffn_samples,
            'fused_ffn_performance_samples': fused_ffn_samples,
            'packed_projection_performance_samples': packed_projection_samples,
            'full_group_performance_samples': full_group_samples}


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--replay-patches', action='store_true')
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    result = check(root)
    if args.replay_patches:
        subprocess.run(['python3', str(root / 'scripts/check_patches.py')], cwd=root, check=True)
        result['patch_replay'] = 'passed'
    print(json.dumps(result, ensure_ascii=False, indent=2))
