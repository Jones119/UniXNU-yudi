#!/usr/bin/env python3
"""Decode yudi GCC GPLL0 LUCID_EVO snapshot values without touching hardware.

Reference: pinned yudi-t-oss drivers/clk/qcom/clk-alpha-pll.c
alpha_pll_lucid_evo_recalc_rate() and alpha_pll_calc_rate(), with bi_tcxo =
19.2 MHz. The main-div parent is GPLL0/out_even with post_div_table {1 -> 2}.
No value produced here proves that a GPUCC branch or RCG is enabled.

derive_gpll0_parent() additionally turns one snapshot into the A1 preconditions:
gcc_gpll0 uses clk_alpha_pll_fixed_lucid_evo_ops (no set_rate), so XNU must
never reprogram it; it may only vote bit0 of 0x62018 when USER_CTL bit25 (FSM)
is set, and request the GCC 0x62000 branch. BRANCH_HALT_DELAY has no readiness
bit, so bit16 is a request, never proof.
"""
from __future__ import annotations

import argparse
import json
import re
from pathlib import Path

TCXO_HZ = 19_200_000
L_MASK = 0xFFFF
LOCK_BIT = 31
# gcc_gpll0_out_even.clkr posts .post_div_shift = 10 (not the generic 8).
USER_CTL_POST_DIV_SHIFT = 10
USER_CTL_POST_DIV_MASK = 0xF
# gcc_gpll0_out_even: only table entry {register value 1, divider 2}.
POST_DIV_TABLE = {1: 2}

# gcc_gpll0.clkr.enable_reg 0x62018, enable_mask BIT(0); other GCC PLL votes
# share this register, so any write must RMW bit0 only.
GPLL0_VOTE_BIT = 0
# LUCID_EVO_ENABLE_VOTE_RUN in USER_CTL: enable is a vote, not OUTCTRL programming.
GPLL0_VOTE_RUN_BIT = 25
# gcc_gpu_gpll0_clk_src / gcc_gpu_gpll0_div_clk_src share 0x62000 with
# BRANCH_HALT_DELAY; bit15=main, bit16=div. The GPUCC parent map selects
# P_GPLL0_OUT_MAIN_DIV as src_sel 6.
GPU_GPLL0_MAIN_BIT = 15
GPU_GPLL0_DIV_BIT = 16
# gpu_cc_gmu_clk_src: F(200000000, P_GPLL0_OUT_MAIN_DIV, 1.5) -> raw 2.
# gpu_cc_hub_clk_src: F(150000000, P_GPLL0_OUT_MAIN_DIV, 2) -> raw 3.
# clk_rcg2 calc_rate(): rate = parent * 2 / (raw + 1).
GMU_TARGET_HZ = 200_000_000
HUB_TARGET_HZ = 150_000_000
GMU_PRE_DIV_RAW = 2
HUB_PRE_DIV_RAW = 3


def round_up_khz(rate_hz: int) -> int:
    return ((rate_hz + 999) // 1000) * 1000


def decode_lucid_evo(mode: int, l_val: int, alpha: int, user_ctl: int) -> dict:
    l = l_val & L_MASK
    locked = bool(mode & (1 << LOCK_BIT))
    # 16-bit ALPHA. alpha_pll_calc_rate(): prate*l + (prate*a >> 16),
    # then round up to the nearest kHz. This is the LUCID_EVO recalc path,
    # which always reads ALPHA; do not add the generic PLL_ALPHA_EN gate from
    # alpha_pll_recalc_rate(). GPUCC Cape PLL0/1 use the same recalc helper.
    raw = TCXO_HZ * l + ((TCXO_HZ * (alpha & 0xFFFF)) >> 16)
    rate = round_up_khz(raw) if l else 0
    post_raw = (user_ctl >> USER_CTL_POST_DIV_SHIFT) & USER_CTL_POST_DIV_MASK
    # clk_alpha_pll_postdiv_fabia_recalc_rate() defaults div=1 when the raw
    # value is absent from the table, so an unlisted value is a bypass, not an
    # unknown divider.
    postdiv_known = post_raw in POST_DIV_TABLE
    postdiv = POST_DIV_TABLE.get(post_raw, 1)
    valid = locked and l != 0 and rate != 0
    return {
        'locked': locked,
        'l': l,
        'alpha': alpha & 0xFFFF,
        'raw_rate_hz': raw,
        'pll_rate_hz': rate if valid else None,
        'main_div2_hz': (rate // 2) if valid else None,
        'postdiv_raw': post_raw,
        'postdiv_known': postdiv_known,
        'postdiv_defaulted': not postdiv_known,
        'postdiv': postdiv,
        'gpu_gpll0_div_hz': (rate // postdiv) if valid else None,
        'rate_valid': valid,
        'note': 'rate calculation is valid only when locked and L!=0; '
                'gpu_gpll0_div_hz does not assert the GCC branch is enabled',
    }


CAPE_PLL_EXPECTED = {
    0: {'l': 0x1d, 'alpha': 0xb000},
    1: {'l': 0x34, 'alpha': 0x1555},
}


def decode_gpucc_cape_pll(index: int, mode: int, opmode: int, l_val: int,
                          alpha: int) -> dict:
    """Decode a read-only GPUCC Cape PLL0/1 snapshot.

    trion_pll_is_enabled() requires OPMODE bit0=RUN and MODE bit0=OUTCTRL;
    MODE bit31 is LOCK_DET. Nominal rate and register match do not prove that
    a parent branch, RCG or GMU is running.
    """
    if index not in CAPE_PLL_EXPECTED:
        raise ValueError('GPUCC PLL index must be 0 or 1')
    expected = CAPE_PLL_EXPECTED[index]
    decoded = decode_lucid_evo(mode, l_val, alpha, 0)
    l, a = decoded['l'], decoded['alpha']
    return {
        'pll': index,
        'outctrl': bool(mode & (1 << 0)),
        'reset_n': bool(mode & (1 << 2)),
        'locked': decoded['locked'],
        'opmode_run': bool(opmode & 1),
        'enabled': bool((opmode & 1) and (mode & (1 << 0))),
        'l': l,
        'alpha': a,
        'nominal_rate_hz': decoded['pll_rate_hz'],
        'matches_cape_fixup': (l == expected['l'] and a == expected['alpha']),
        'not_a_clock_measurement': True,
    }


def decode_gpu_gpll0_branches(value: int) -> dict:
    # gcc_gpu_gpll0_clk_src bit15 and gcc_gpu_gpll0_div_clk_src bit16.
    # BRANCH_HALT_DELAY: these bits are requests, not readiness proof.
    return {
        'gpll0_main_request': bool(value & (1 << GPU_GPLL0_MAIN_BIT)),
        'gpll0_div_request': bool(value & (1 << GPU_GPLL0_DIV_BIT)),
        'halt_check': 'BRANCH_HALT_DELAY',
    }


def derive_gpll0_parent(decoded: dict, mode: int, user_ctl: int,
                        opmode: int | None, branch_value: int | None,
                        vote_value: int | None) -> dict:
    """Derive A1 preconditions and GPUCC parent rates from one GPLL0 snapshot.

    gcc_gpll0 is fixed (no set_rate): its L/ALPHA came from earlier firmware.
    A1 may only request the GCC branch/vote. In FSM mode (USER_CTL bit25) the
    hardware FSM owns OPMODE: the observed OPMODE=0 is compatible with a locked,
    voted PLL and must not be rejected using trion's direct-mode RUN+OUTCTRL
    test. In direct mode require OPMODE RUN and MODE OUTCTRL. Derived RCG rates
    are table arithmetic on L/ALPHA, not a measurement; a mismatch with
    200/150 MHz blocks A1 pending review.
    """
    out_even = decoded['gpu_gpll0_div_hz']
    fsm_vote_run = bool(user_ctl & (1 << GPLL0_VOTE_RUN_BIT))
    run_outctrl = None if opmode is None else bool(
        (opmode & 0x1) and (mode & 0x1))
    vote_request = None if vote_value is None else bool(
        vote_value & (1 << GPLL0_VOTE_BIT))
    blocked = []
    if not decoded['locked']:
        blocked.append('gpll0_not_locked')
    if not decoded['l']:
        blocked.append('gpll0_l_zero')
    if out_even is None:
        blocked.append('gpll0_out_even_unknown')
    if fsm_vote_run:
        # alpha_pll_lucid_evo_enable() only calls clk_enable_regmap() (the
        # vote) and waits for MODE lock in this mode. trion_pll_is_enabled()
        # still reports OPMODE RUN && OUTCTRL, so it is a raw/Linux-is_enabled
        # diagnostic here, not the FSM readiness criterion.
        if vote_request is None:
            blocked.append('gpll0_vote_unknown')
    else:
        if opmode is None:
            blocked.append('gpll0_opmode_missing')
        elif not run_outctrl:
            blocked.append('gpll0_not_run_outctrl')
    if branch_value is None:
        blocked.append('gpu_gpll0_branch_unknown')

    def rcg(target, raw):
        return {
            'target_hz': target,
            'src_sel': 6,
            'pre_div_raw': raw,
            'div': (raw + 1) / 2,
            'derived_hz': (out_even * 2 // (raw + 1)) if out_even else None,
        }

    gmu = rcg(GMU_TARGET_HZ, GMU_PRE_DIV_RAW)
    hub = rcg(HUB_TARGET_HZ, HUB_PRE_DIV_RAW)
    matches = (gmu['derived_hz'] == GMU_TARGET_HZ and
               hub['derived_hz'] == HUB_TARGET_HZ)
    if not matches:
        blocked.append('parent_rate_not_nominal')
    return {
        'gpll0_hz': decoded['pll_rate_hz'],
        'out_even_hz': out_even,
        'postdiv_raw': decoded['postdiv_raw'],
        'postdiv_defaulted': decoded['postdiv_defaulted'],
        'fsm_vote_run': fsm_vote_run,
        'pll_run_outctrl': run_outctrl,
        'vote_request': vote_request,
        'main_branch_request': (None if branch_value is None
                                else bool(branch_value &
                                          (1 << GPU_GPLL0_MAIN_BIT))),
        'div_branch_request': (None if branch_value is None
                               else bool(branch_value &
                                         (1 << GPU_GPLL0_DIV_BIT))),
        'branch_halt_check': 'BRANCH_HALT_DELAY',
        'gmu': gmu,
        'hub': hub,
        'derived_matches_freq_table': matches,
        'gpll0_nominal_600mhz': decoded['pll_rate_hz'] == 600_000_000,
        'a1_parent_usable': not blocked,
        'a1_blocked_by': blocked,
        'note': 'div/main branch bits are enable requests and cannot prove the '
                'GCC branch is running; in FSM mode lock+vote is the readiness '
                'evidence and OPMODE=0 is not an A1 blocker; A1 must not '
                'program GPLL0 L/ALPHA/PCAL',
    }



def parse_gpucc_cape_pll_sets(text: str) -> list[dict]:
    """Return complete PLL0/1 snapshots, segmented by stage3 start lines."""
    sets = []
    current = {}
    for line in text.splitlines():
        if 'yudi-gpuclk: stage=3' in line:
            if current:
                sets.append(current)
            current = {}
        match = re.search(
            r'yudi-gpuclk: gpucc\+0x[0-9a-f]+\s+'
            r'gpu_pll([01])_(pll_mode|pll_opmode|pll_l_val|pll_alpha)'
            r'=([0-9a-fA-F]+)', line)
        if not match:
            continue
        index = int(match.group(1))
        fields = current.setdefault(index, {})
        fields[match.group(2)] = int(match.group(3), 16)
    if current:
        sets.append(current)

    decoded = []
    required = {'pll_mode', 'pll_opmode', 'pll_l_val', 'pll_alpha'}
    for snapshot in sets:
        if all(required <= snapshot.get(i, {}).keys() for i in (0, 1)):
            decoded.append({
                f'pll{i}': decode_gpucc_cape_pll(
                    i, snapshot[i]['pll_mode'], snapshot[i]['pll_opmode'],
                    snapshot[i]['pll_l_val'], snapshot[i]['pll_alpha'])
                for i in (0, 1)
            })
    return decoded


def parse_log_line(text: str) -> dict[str, int]:
    values = {}
    for name, value in re.findall(
            r'\b(gpll0_mode|gpll0_opmode|gpll0_l_val|gpll0_alpha|gpll0_user_ctl|gpll0_vote|gpu_gpll0_branches)=([0-9a-fA-F]+)',
            text):
        values[name] = int(value, 16)
    return values


def summarize(values: dict[str, int]) -> dict:
    missing = {'gpll0_mode', 'gpll0_l_val', 'gpll0_alpha', 'gpll0_user_ctl'} - values.keys()
    if missing:
        raise ValueError('missing: ' + ', '.join(sorted(missing)))
    result = decode_lucid_evo(values['gpll0_mode'], values['gpll0_l_val'],
                              values['gpll0_alpha'], values['gpll0_user_ctl'])
    if 'gpll0_vote' in values:
        result['gpll0_vote_request'] = bool(values['gpll0_vote'] & 1)
    if 'gpu_gpll0_branches' in values:
        result.update(decode_gpu_gpll0_branches(values['gpu_gpll0_branches']))
    if 'gpll0_vote' in values or 'gpu_gpll0_branches' in values:
        result['parent_chain'] = derive_gpll0_parent(
            result, values['gpll0_mode'], values['gpll0_user_ctl'],
            values.get('gpll0_opmode'), values.get('gpu_gpll0_branches'),
            values.get('gpll0_vote'))
    return result


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument('log', nargs='?', type=Path,
                        help='kmsg/report file; reads all matching gpll0/gpu branch fields')
    parser.add_argument('--text', help='single line containing name=hex fields')
    args = parser.parse_args()
    if args.text:
        values = parse_log_line(args.text)
        print(json.dumps(summarize(values), indent=2))
        return 0
    if not args.log:
        parser.error('provide a log path or --text')
    # Each boot prints one snapshot. Use the last complete set, but expose how
    # many sets were found so an old/new session cannot be silently mixed.
    text = args.log.read_text(errors='replace')
    lines = [line for line in text.splitlines() if 'gpll0_mode=' in line]
    if not lines:
        raise SystemExit('no gpll0_mode line found')
    # Values are printed on separate lines; collect in order, resetting when a
    # new MODE line appears. This intentionally handles the probe's one-line-per-
    # register format rather than requiring one combined line.
    sets = []
    current = {}
    for line in text.splitlines():
        found = parse_log_line(line)
        if 'gpll0_mode' in found:
            if current:
                sets.append(current)
            current = {}
        current.update(found)
    if current:
        sets.append(current)
    complete = [v for v in sets if not ({'gpll0_mode', 'gpll0_l_val',
                                        'gpll0_alpha', 'gpll0_user_ctl'} - v.keys())]
    if not complete:
        raise SystemExit(f'found {len(sets)} incomplete GPLL0 snapshot set(s)')
    cape_sets = parse_gpucc_cape_pll_sets(text)
    print(json.dumps({'snapshot_sets': len(sets), 'complete_sets': len(complete),
                      'latest': summarize(complete[-1]),
                      'gpucc_cape_complete_sets': len(cape_sets),
                      'gpucc_cape_latest': cape_sets[-1] if cape_sets else None},
                     indent=2))
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
