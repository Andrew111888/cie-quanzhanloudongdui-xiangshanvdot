"""Map a generated VIMacU hierarchy and report its area and setup paths."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def snapshot_rtl(directory, output):
    """Copy the top and the generated submodules that it instantiates."""
    output.mkdir()
    instance = re.compile(r'^  ([A-Za-z_]\w*) [A-Za-z_]\w*\s*\(', re.M)
    pending = {'VIMacU'}
    files = {}
    while pending:
        name = min(pending)
        pending.remove(name)
        source = directory / (name + '.sv')
        text = source.read_text()
        target = output / source.name
        shutil.copy2(source, target)
        files[name] = target
        pending.update(child for child in instance.findall(text)
                       if child not in files and (directory / (child + '.sv')).is_file())
    return files


def logged(command, path):
    with path.open('w') as log:
        subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, check=True)
    return path.read_text()


def port_patterns(ports, direction):
    return ' '.join(name + ('*' if len(port['bits']) > 1 else '')
                    for name, port in ports.items()
                    if port['direction'] == direction and name != 'clock')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--rtl', type=Path, required=True)
    parser.add_argument('--tools', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()

    tool_dir = args.tools.resolve(strict=True)
    yosys = tool_dir / 'sysroot/usr/bin/yosys'
    abc = tool_dir / 'sysroot/usr/bin/yosys-abc'
    sta = tool_dir / 'sysroot/usr/bin/sta'
    liberty = tool_dir / 'NangateOpenCellLibrary_typical.lib'
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=False)
    sources = snapshot_rtl(args.rtl.resolve(), output / 'rtl')
    assert digest(liberty) == '8d540a4d4cf6d09d27c87ad067857a9c0c2eeb023ab7a56e058cd3113db4e9b1'

    # Keep the same mapping target and zero-wire model as the arithmetic study.
    zero_lib = output / 'zero-wire.lib'
    original = liberty.read_text()
    setting = 'default_wire_load : "5K_hvratio_1_1" ;'
    assert original.count(setting) == 1
    zero_lib.write_text(original.replace(setting, '''
    wire_load("VDOT_ZERO_WIRE") {
      resistance : 0; capacitance : 0; area : 0; slope : 0; fanout_length(1,0);
    }
    default_wire_load : "VDOT_ZERO_WIRE" ;
'''))

    mapped_json = output / 'mapped.json'
    mapped_verilog = output / 'mapped.v'
    synth = output / 'synth.ys'
    abc_constraints = output / 'abc.constr'
    abc_constraints.write_text('set_driving_cell BUF_X2\nset_load 5.0\n')
    inputs = ' '.join('"' + str(path) + '"' for path in sources.values())
    synth.write_text(f'''
read_liberty -lib "{liberty}"
read_verilog -sv -DSYNTHESIS {inputs}
hierarchy -check -top VIMacU
synth -top VIMacU -flatten -noabc
dffunmap
dfflibmap -liberty "{liberty}"
abc -exe {abc} -liberty "{liberty}" -constr "{abc_constraints}" -D 1000
delete t:$scopeinfo
clean
check -assert
stat -liberty "{liberty}"
write_json "{mapped_json}"
write_verilog -noattr -simple-lhs "{mapped_verilog}"
''')
    synth_log = logged([yosys, '-Q', '-s', synth], output / 'synth.log')
    area = float(re.search(r"Chip area for module '\\VIMacU': ([\d.]+)", synth_log)[1])
    mapped = json.loads(mapped_json.read_text())['modules']['VIMacU']
    ports = mapped['ports']
    input_names = port_patterns(ports, 'input')
    output_names = port_patterns(ports, 'output')

    tcl = output / 'timing.tcl'
    tcl.write_text(f'''
read_liberty "{zero_lib}"
read_verilog "{mapped_verilog}"
link_design VIMacU
set_units -time ns -capacitance fF
create_clock -name clk -period 4.000 [get_ports clock]
set_input_delay 0.100 -clock clk [get_ports {{{input_names}}}]
set_output_delay 0.100 -clock clk [get_ports {{{output_names}}}]
set_input_transition 0.050 [get_ports {{{input_names}}}]
set_load 5.000 [get_ports {{{output_names}}}]
set_clock_uncertainty 0.020 [get_clocks clk]
set_wire_load_model -name VDOT_ZERO_WIRE
check_setup -verbose
puts "ALL_PATHS"
report_checks -path_delay max -group_count 2 -sort_by_slack -digits 6
puts "RESULT_PATHS"
report_checks -path_delay max -to [get_ports {{io_out_bits_res_data*}}] -group_count 2 -sort_by_slack -digits 6
puts "SUMMARY"
report_worst_slack -digits 6
report_tns -digits 6
exit
''')
    timing = logged([sta, '-exit', tcl], output / 'timing.log')
    if re.search(r'^Error:', timing, re.M):
        raise RuntimeError('See timing.log')
    wns = float(re.search(r'^worst slack (-?[\d.]+)', timing, re.M)[1])
    data_section = timing.split('RESULT_PATHS', 1)[1].split('SUMMARY', 1)[0]
    data_slack = float(re.search(r'^\s*(-?[\d.]+)\s+slack', data_section, re.M)[1])
    receipt = {
        'top': 'VIMacU',
        'scope': 'generated FU, two VIMac64b lanes, mask merge and local control',
        'sources': {path.name: digest(path) for path in sources.values()},
        'public_ports': {name: [port['direction'], len(port['bits'])] for name, port in ports.items()},
        'library_sha256': digest(liberty),
        'tools_sha256': {path.name: digest(path) for path in (yosys, abc, sta)},
        'abc_target_ps': 1000,
        'abc_drive': 'BUF_X2',
        'clock_period_ns': 4.0,
        'input_output_delay_ns': 0.1,
        'input_transition_ns': 0.05,
        'clock_uncertainty_ns': 0.02,
        'output_load_fF': 5.0,
        'area_liberty_units': area,
        'mapped_cell_count': len(mapped['cells']),
        'setup_slack_ns': wns,
        'data_output_setup_slack_ns': data_slack,
    }
    (output / 'results.json').write_text(json.dumps(receipt, indent=2) + '\n')
    print(f'VIMAC_PPA area={area} setup={wns} output_setup={data_slack} {output}')


if __name__ == '__main__':
    main()
