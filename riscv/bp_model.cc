// See LICENSE for license details.

#include "bp_model.h"
#include <algorithm>
#include <chrono>
#include <cinttypes>
#include <cstdio>

static double now_seconds()
{
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void bp_model_t::configure(const bp_options_t& o, const std::vector<branch_predictor_t*>& bps)
{
  opts = o;
  preds.clear();
  digest_preds = 0;
  for (auto bp : bps) {
    preds.emplace_back();
    pred_t& pr = preds.back();
    pr.bp.reset(bp);
    if (branch_predictor_is_cbp(bp->name()))
      pr.cbp = static_cast<branch_predictor_cbp_t*>(bp);
    if (branch_predictor_has_digests(bp->name())) {
      pr.rd = static_cast<branch_predictor_rd_t*>(bp);
      pr.digest_regs = pr.rd->digest_registers() & 0xfffffffeull;  // x1-x31 (integer only)
      unsigned d = std::min(16u, std::max(1u, pr.rd->digest_bits()));
      pr.digest_mask = (1u << d) - 1;
      digest_preds++;
    }
    bp->initialize_branch_predictor();
  }
  has_digests = digest_preds > 0;
  has_cbp = false;
  for (auto& p : preds)
    has_cbp |= p.cbp != nullptr;
  cbp_events.clear();
  cbp_base = 0;
  for (auto& x : prod)
    x = NEVER;
  track_packets = opts.packet_history || opts.slot_predicts;
  HIST_MASK = opts.history_bits >= 64 ? ~0ull : (1ull << opts.history_bits) - 1;
  slot_preds.assign(preds.size() * (opts.fetch_bytes / 2), 0);
  ring.assign(opts.report_depth, ring_entry_t{});
  insns = branches = hist = ring_count = 0;
  roi_pos = roi_branches = 0;
  window = windows_measured = 0;
  next_progress = opts.progress ? opts.progress : UINT64_MAX;
  ckpt_next = 0;
  ckpt_due = false;
  next_ckpt_pos = opts.checkpoints.empty() ? UINT64_MAX : opts.checkpoints[0];
  start_time = last_time = now_seconds();
  last_progress_pos = 0;
  if (opts.windowed) {
    phase = SKIP;
    next_boundary = opts.windows.empty() ? UINT64_MAX : opts.windows[0].start;
  } else {
    phase = MEASURE;
    next_boundary = UINT64_MAX;
  }
  packet_open = packet_predicted = packet_saw_not_taken = false;
  pending.clear();
  pending_snaps.clear();
  pending_head = 0;
  sites.clear();
  if (bbv_file)
    fclose(bbv_file);
  bbv_file = nullptr;
  if (!opts.bbv_path.empty() && opts.bbv_interval) {
    bbv_file = fopen(opts.bbv_path.c_str(), "w");
    if (!bbv_file) {
      fprintf(stderr, "--bbv: cannot write %s\n", opts.bbv_path.c_str());
      exit(-1);
    }
  }
  bbv_ids.clear();
  bbv_counts.assign(1, 0);
  bbv_touched.clear();
  bbv_len = bbv_intervals = 0;
}

bp_model_t::~bp_model_t()
{
  if (bbv_file)
    fclose(bbv_file);
}

void bp_model_t::bbv_end_block()
{
  if (!bbv_len)
    return;
  auto it = bbv_ids.find(bbv_start);
  uint32_t id;
  if (it == bbv_ids.end()) {
    id = bbv_counts.size();
    bbv_ids.emplace(bbv_start, id);
    bbv_counts.push_back(0);
  } else {
    id = it->second;
  }
  if (!bbv_counts[id])
    bbv_touched.push_back(id);
  bbv_counts[id] += bbv_len;
  bbv_len = 0;
}

// A block that spans the boundary is split: each interval counts its part.
void bp_model_t::bbv_end_interval()
{
  bbv_end_block();
  fputc('T', bbv_file);
  for (uint32_t id : bbv_touched) {
    fprintf(bbv_file, ":%u:%" PRIu64 " ", id, bbv_counts[id]);
    bbv_counts[id] = 0;
  }
  fputc('\n', bbv_file);
  bbv_touched.clear();
  bbv_intervals++;
}

// Each digest predictor's view of the registers at the prediction point of
// the branch at counted position i (see bp_options_t::digest_delay).
void bp_model_t::take_snapshots(uint64_t i, const uint64_t* xregs)
{
  for (auto& pr : preds) {
    if (!pr.rd)
      continue;
    pr.snap.valid = 0;
    for (uint64_t m = pr.digest_regs; m; m &= m - 1) {
      unsigned r = __builtin_ctzll(m);
      if (prod[r] == NEVER)
        continue;
      uint64_t age = i - prod[r];
      if (opts.digest_stale && age > opts.digest_stale)
        continue;
      if (age < opts.digest_delay && prod[r] >= pr.last_mispredict)
        continue;
      pr.snap.d[r] = pr.rd->digest_value(xregs[r], r) & pr.digest_mask;
      pr.snap.valid |= 1ull << r;
    }
  }
}

std::vector<std::string> bp_model_t::names() const
{
  std::vector<std::string> v;
  for (auto& p : preds)
    v.push_back(p.bp->name());
  return v;
}

// Called when the instruction at position next_boundary arrives.
void bp_model_t::advance_phase()
{
  const bp_window_t& w = opts.windows[window];
  switch (phase) {
    case SKIP:
      phase = WARM;
      next_boundary = w.start + w.warm;
      break;
    case WARM:
      phase = MEASURE;
      next_boundary = w.start + w.warm + w.measure;
      ring_count = 0;  // a snapshot's context never spans two windows
      break;
    case MEASURE:
      windows_measured++;
      drain_updates(0);
      cbp_flush();
      window++;
      if (window < opts.windows.size()) {
        phase = SKIP;
        next_boundary = opts.windows[window].start;
      } else {
        phase = DONE;
        next_boundary = UINT64_MAX;
      }
      break;
    case DONE:
      next_boundary = UINT64_MAX;
      break;
  }
}

void bp_model_t::checkpoint_taken()
{
  ckpt_due = false;
  ckpt_next++;
  next_ckpt_pos = ckpt_next < opts.checkpoints.size() ? opts.checkpoints[ckpt_next] : UINT64_MAX;
}

void bp_model_t::save(std::ostream& o) const
{
  o << "roi_pos " << roi_pos << "\nroi_branches " << roi_branches << "\nhist " << hist
    << "\npacket " << packet_open << " " << packet_saw_not_taken << " " << block << " "
    << next_pc << " " << packet_hist << "\n";
  for (unsigned r = 1; r < 32; r++)
    if (prod[r] != NEVER)
      o << "prod " << r << " " << prod[r] << "\n";
}

// Continue from a checkpoint: positions, history and the open packet as they
// were. Windows, progress lines and checkpoints before this position are
// skipped (a window that has already begun starts from here).
void bp_model_t::restore(std::istream& in)
{
  std::string key;
  while (in >> key) {
    if (key == "roi_pos") in >> roi_pos;
    else if (key == "roi_branches") in >> roi_branches;
    else if (key == "hist") in >> hist;
    else if (key == "packet")
      in >> packet_open >> packet_saw_not_taken >> block >> next_pc >> packet_hist;
    else if (key == "prod") {
      unsigned r;
      uint64_t v;
      in >> r >> v;
      if (r < 32) prod[r] = v;
    }
  }
  packet_predicted = false;
  hist &= HIST_MASK;
  packet_hist &= HIST_MASK;
  packet_pos = roi_pos;
  if (opts.progress)
    next_progress = (roi_pos / opts.progress + 1) * opts.progress;
  while (ckpt_next < opts.checkpoints.size() && opts.checkpoints[ckpt_next] <= roi_pos)
    ckpt_next++;
  next_ckpt_pos = ckpt_next < opts.checkpoints.size() ? opts.checkpoints[ckpt_next] : UINT64_MAX;
  start_time = last_time = now_seconds();
  last_progress_pos = roi_pos;
}

// One line per opts.progress counted instructions, so a long run can be
// followed in its log (the totals are otherwise printed only at exit).
void bp_model_t::print_progress()
{
  static const char* names[] = {"skip", "warm", "measure", "done"};
  double t = now_seconds();
  double rate = t > last_time ? (roi_pos - last_progress_pos) / (t - last_time) / 1e6 : 0.0;
  fprintf(stderr, "bpred-progress roi_insns=%" PRIu64 " roi_branches=%" PRIu64 " phase=%s window=%zu/%zu"
          " elapsed_s=%.0f mips=%.1f\n", roi_pos, roi_branches, names[phase],
          opts.windowed ? std::min(window + 1, opts.windows.size()) : 1,
          opts.windowed ? opts.windows.size() : 1, t - start_time, rate);
  fflush(stderr);
  last_time = t;
  last_progress_pos = roi_pos;
  next_progress += opts.progress;
}

void bp_model_t::open_packet(uint64_t pc)
{
  // The previous packet ended without a taken conditional branch: it adds a
  // 0 if it held a not-taken branch, and nothing if it held none.
  if (packet_open && packet_saw_not_taken && opts.packet_history)
    hist = (hist << 1) & HIST_MASK;
  packet_open = true;
  packet_predicted = false;
  packet_saw_not_taken = false;
  block = pc / opts.fetch_bytes;
  packet_hist = hist;
  packet_pos = roi_pos - 1;
}

void bp_model_t::drain_updates(size_t keep)
{
  while (pending.size() - pending_head > keep) {
    const update_t& u = pending[pending_head];
    const reg_digests_t* snaps = digest_preds ? &pending_snaps[pending_head * digest_preds] : nullptr;
    pending_head++;
    size_t k = 0;
    for (auto& p : preds) {
      if (p.cbp)
        continue;
      if (p.rd)
        p.rd->update_branch_rd(u.pc, u.hist, &snaps[k++], u.taken);
      else
        p.bp->update_branch(u.pc, u.hist, u.taken);
    }
  }
  if (pending_head == pending.size()) {
    pending.clear();
    pending_snaps.clear();
    pending_head = 0;
  } else if (pending_head > 1024 && pending_head * 2 > pending.size()) {
    pending.erase(pending.begin(), pending.begin() + pending_head);
    pending_snaps.erase(pending_snaps.begin(), pending_snaps.begin() + pending_head * digest_preds);
    pending_head = 0;
  }
}

void bp_model_t::drain_updates_before(uint64_t pos)
{
  size_t n = pending_head;
  while (n < pending.size() && pending[n].pos <= pos)
    n++;
  drain_updates(pending.size() - n);
}

// Deliver predictor pr's executes that are due, oldest first: branches at
// positions < br_limit, other instructions at positions < val_limit, and
// everything its last misprediction resolved (or everything, if all is set).
static bool cbp_is_branch(uint8_t cls)
{
  return cls == CBP_COND_BRANCH || cls == CBP_UNCOND_DIRECT || cls == CBP_UNCOND_INDIRECT ||
         cls == CBP_CALL_DIRECT || cls == CBP_CALL_INDIRECT || cls == CBP_RETURN;
}

void bp_model_t::cbp_execute_upto(pred_t& pr, uint64_t br_limit, uint64_t val_limit, bool all)
{
  const uint64_t end = cbp_base + cbp_events.size();
  const size_t p = &pr - preds.data();
  auto skip = [&](uint64_t& c, bool want_branch) {
    while (c < end && cbp_is_branch(cbp_events[c - cbp_base].in.cls) != want_branch)
      c++;
  };
  auto due = [&](uint64_t c, uint64_t limit) {
    if (c >= end)
      return false;
    const uint64_t seq = cbp_events[c - cbp_base].in.seq;
    return all || seq < limit || seq < pr.cbp_resolved;
  };
  for (;;) {
    skip(pr.cbp_next_br, true);
    skip(pr.cbp_next_val, false);
    const bool b = due(pr.cbp_next_br, br_limit), v = due(pr.cbp_next_val, val_limit);
    if (!b && !v)
      break;
    uint64_t& c = (b && (!v || pr.cbp_next_br < pr.cbp_next_val)) ? pr.cbp_next_br : pr.cbp_next_val;
    const cbp_event_t& ev = cbp_events[c - cbp_base];
    pr.cbp->cbp_execute(ev.in, (ev.pred_taken >> p) & 1);
    c++;
  }
}

// End of a window: everything in flight executes.
void bp_model_t::cbp_flush()
{
  if (!has_cbp)
    return;
  for (auto& pr : preds)
    if (pr.cbp) {
      cbp_execute_upto(pr, 0, 0, true);
      pr.cbp_next_br = pr.cbp_next_val = cbp_base + cbp_events.size();
      pr.cbp_resolved = 0;
    }
  cbp_base += cbp_events.size();
  cbp_events.clear();
}

void bp_model_t::on_insn_cbp(const cbp_insn_t& in)
{
  if (phase == SKIP || phase == DONE)
    return;
  // Branch j has executed when instruction j + max(lag, 1) enters, as the
  // branch updates of the other predictors (drain_updates_before); any other
  // instruction j when j + max(lag, digest_delay, 1) enters.
  const uint64_t lag = std::max<uint64_t>(1, opts.update_lag_insns ? opts.update_lag : 0);
  const uint64_t vlag = std::max<uint64_t>(lag, opts.digest_delay);
  const uint64_t br_limit = in.seq >= lag ? in.seq - lag + 1 : 0;
  const uint64_t val_limit = in.seq >= vlag ? in.seq - vlag + 1 : 0;
  uint64_t oldest = UINT64_MAX;
  for (auto& pr : preds)
    if (pr.cbp) {
      cbp_execute_upto(pr, br_limit, val_limit, false);
      oldest = std::min({oldest, pr.cbp_next_br, pr.cbp_next_val});
    }
  if (oldest > cbp_base + 4096 && oldest - cbp_base > cbp_events.size() / 2) {
    cbp_events.erase(cbp_events.begin(), cbp_events.begin() + (oldest - cbp_base));
    cbp_base = oldest;
  }
  cbp_events.push_back({in, 0});
  // Unconditional branches are reported at once; conditional ones after
  // their prediction (on_branch).
  const bool uncond = in.cls == CBP_UNCOND_DIRECT || in.cls == CBP_UNCOND_INDIRECT ||
                      in.cls == CBP_CALL_DIRECT || in.cls == CBP_CALL_INDIRECT || in.cls == CBP_RETURN;
  for (auto& pr : preds)
    if (pr.cbp) {
      pr.cbp->cbp_decode(in);
      if (uncond)
        pr.cbp->cbp_spec_update(in, true);
    }
}

void bp_model_t::update_history(bool taken)
{
  if (opts.packet_history) {
    if (taken) {
      hist = ((hist << 1) | 1) & HIST_MASK;
      packet_open = false;  // a taken branch ends the packet
    } else {
      packet_saw_not_taken = true;
    }
  } else {
    hist = ((hist << 1) | taken) & HIST_MASK;
    if (taken)
      packet_open = false;
  }
}

void bp_model_t::on_branch(uint64_t pc, bool taken, const uint64_t* xregs)
{
  roi_branches++;
  if (phase == SKIP || phase == DONE) {
    update_history(taken);
    return;
  }
  // Warm-up drives the predictors exactly as a measured window does, but
  // counts nothing.
  const bool measure = phase == MEASURE;

  // Every branch of a packet is predicted with the packet's history.
  const uint64_t h = opts.packet_history ? packet_hist : hist;
  const unsigned slots = opts.fetch_bytes / 2;

  // Commits that landed before this packet (or branch) was predicted.
  const uint64_t i = roi_pos - 1;  // this branch's counted position
  auto predict = [&](pred_t& pr, uint64_t ip, unsigned char* pred) {
    if (pr.cbp)
      return;  // predicted per branch below
    if (pr.rd)
      pr.rd->predict_branch_rd(ip, h, &pr.snap, pred);
    else
      pr.bp->predict_branch(ip, h, pred);
  };
  if (!track_packets || !packet_predicted) {
    if (!opts.update_lag_insns)
      drain_updates(opts.update_lag);
    else {
      // The packet is predicted when it is fetched: branches committed by
      // then are those at least update_lag instructions older than its start.
      const uint64_t at = track_packets ? packet_pos : i;
      if (at >= opts.update_lag)
        drain_updates_before(at - opts.update_lag);
    }
    if (has_digests)
      take_snapshots(i, xregs);
    if (opts.slot_predicts) {
      const uint64_t base = block * opts.fetch_bytes;
      for (size_t p = 0; p < preds.size(); p++)
        for (unsigned s = 0; s < slots; s++) {
          unsigned char pred = 0;
          predict(preds[p], base + 2 * s, &pred);
          slot_preds[p * slots + s] = pred;
        }
    }
    packet_predicted = true;
  }

  uint32_t miss_mask = 0;
  for (size_t p = 0; p < preds.size(); p++) {
    unsigned char pred = 0;
    pred_t& pr = preds[p];
    if (pr.cbp) {
      // Its decode and earlier executes were delivered by on_insn_cbp().
      pred = pr.cbp->cbp_predict(i, pc);
      cbp_event_t& ev = cbp_events.back();
      if (pred)
        ev.pred_taken |= 1u << p;
      pr.cbp->cbp_spec_update(ev.in, pred != 0);
    } else if (opts.slot_predicts)
      pred = slot_preds[p * slots + (pc % opts.fetch_bytes) / 2];
    else
      predict(pr, pc, &pred);
    if ((pred != 0) != taken) {
      miss_mask |= 1u << p;
      pr.last_mispredict = i;
      pr.cbp_resolved = i + 1;
    }
  }

  if (measure) {
    branches++;
    site_t& site = sites[pc];
    if (site.missed.empty())
      site.missed.resize(preds.size());
    for (size_t p = 0; p < preds.size(); p++)
      if (miss_mask & (1u << p)) {
        preds[p].missed++;
        site.missed[p]++;
      }
    if (!ring.empty()) {
      ring[ring_count % ring.size()] = {pc, miss_mask, (unsigned char)taken};
      ring_count++;
      for (size_t p = 0; p < preds.size(); p++)
        if (miss_mask & (1u << p))
          take_snapshot(p, pc, site);
    }
    site.count++;
    site.taken += taken;
    site.lhist = (site.lhist << 1) | taken;
  }

  pending.push_back({pc, h, i, (unsigned char)taken});
  for (auto& pr : preds)
    if (pr.rd)
      pending_snaps.push_back(pr.snap);
  if (opts.update_lag == 0)
    drain_updates(0);
  update_history(taken);
}

// Reservoir sampling over each predictor's mispredictions, so the snapshots
// are spread over the run and concentrate where it mispredicts most.
void bp_model_t::take_snapshot(size_t p, uint64_t pc, const site_t& site)
{
  pred_t& pr = preds[p];
  size_t slot;
  if (pr.snapshots.size() < opts.report_snapshots) {
    slot = pr.snapshots.size();
    pr.snapshots.emplace_back();
  } else {
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    uint64_t j = rng % pr.missed;
    if (j >= opts.report_snapshots)
      return;
    slot = j;
  }
  snapshot_t& s = pr.snapshots[slot];
  s.pc = pc;
  s.branch = branches - 1;
  s.lhist = site.lhist;
  s.lhist_len = std::min<uint64_t>(site.count, 32);
  uint64_t n = std::min<uint64_t>(ring_count, ring.size());
  s.trace.clear();
  for (uint64_t i = ring_count - n; i < ring_count; i++)
    s.trace.push_back(ring[i % ring.size()]);
}

void bp_model_t::print_config() const
{
  std::string w = "all";
  if (opts.windowed) {
    w = opts.windows.empty() ? "count" : "";
    for (size_t i = 0; i < opts.windows.size(); i++)
      w += (i ? "," : "") + std::to_string(opts.windows[i].start) + "+" +
           std::to_string(opts.windows[i].warm) + "+" + std::to_string(opts.windows[i].measure);
  }
  fprintf(stderr, "bpred-config history=%s history_bits=%u fetch_bytes=%u update_lag=%u%s slot_predicts=%d roi=%d roi_modes=%s"
          " predictors=%zu windows=%s digest_delay=%u digest_stale=%u\n",
          opts.packet_history ? "packet" : "branch", opts.history_bits, opts.fetch_bytes,
          opts.update_lag, opts.update_lag_insns ? "i" : "",
          opts.slot_predicts, opts.roi_only, opts.roi_all_modes ? "all" : "user", preds.size(), w.c_str(), opts.digest_delay,
          opts.digest_stale);
  if (bbv_file) {
    fflush(bbv_file);
    // The last, partial interval is not written (as valgrind's exp-bbv).
    fprintf(stderr, "bpred-bbv file=%s interval=%" PRIu64 " intervals=%" PRIu64 " blocks=%zu unwritten_insns=%" PRIu64 "\n",
            opts.bbv_path.c_str(), opts.bbv_interval, bbv_intervals, bbv_ids.size(),
            roi_pos % opts.bbv_interval);
  }
}

void bp_model_t::print(const char* name, uint32_t core) const
{
  size_t p = 0;
  while (p < preds.size() && std::string(name) != preds[p].bp->name())
    p++;
  if (p == preds.size())
    return;
  const pred_t& pr = preds[p];

  fprintf(stderr, "branch predictor '%s': core %3" PRIu32 ": %" PRIu64
          " branches, %" PRIu64 " mispredicted, accuracy %.4f%%\n",
          name, core, branches, pr.missed,
          branches ? 100.0 * (branches - pr.missed) / branches : 0.0);
  // insns/branches are the measured ones; roi_* count the whole stream.  A
  // window cut short by the end of the run counts as measured.
  size_t done = windows_measured + (phase == MEASURE && opts.windowed ? 1 : 0);
  fprintf(stderr, "bpred-summary name=%s core=%" PRIu32 " insns=%" PRIu64 " branches=%" PRIu64
          " mispredicted=%" PRIu64 " mpki=%.4f accuracy=%.4f roi_insns=%" PRIu64
          " roi_branches=%" PRIu64 " windows=%zu/%zu digest_bits=%u\n", name, core, insns, branches,
          pr.missed, insns ? 1000.0 * pr.missed / insns : 0.0,
          branches ? 100.0 * (branches - pr.missed) / branches : 0.0, roi_pos, roi_branches,
          opts.windowed ? done : 1, opts.windowed ? opts.windows.size() : 1,
          // register-file bits the predictor sees: bits per digest x registers digested
          pr.rd ? unsigned(__builtin_popcount(pr.digest_mask) * __builtin_popcountll(pr.digest_regs)) : 0u);

  // Worst sites: most mispredictions first.
  std::vector<std::pair<uint64_t, const site_t*>> worst;
  for (auto& kv : sites)
    if (kv.second.missed[p])
      worst.push_back({kv.first, &kv.second});
  size_t n = std::min<size_t>(worst.size(), opts.report_sites);
  std::partial_sort(worst.begin(), worst.begin() + n, worst.end(), [p](auto& a, auto& b) {
    if (a.second->missed[p] != b.second->missed[p])
      return a.second->missed[p] > b.second->missed[p];
    return a.first < b.first;
  });
  for (size_t i = 0; i < n; i++) {
    const site_t& s = *worst[i].second;
    fprintf(stderr, "bpred-site name=%s core=%" PRIu32 " rank=%zu pc=0x%" PRIx64 " count=%" PRIu64
            " taken=%" PRIu64 " mispredicted=%" PRIu64 "\n", name, core, i + 1, worst[i].first,
            s.count, s.taken, s.missed[p]);
  }

  // Snapshots, in program order.  lhist is the site's own outcomes before
  // the mispredicted one, oldest first; trace is the preceding branches,
  // oldest first, ending with the mispredicted branch: pc:T|N, with ! where
  // this predictor mispredicted.
  std::vector<const snapshot_t*> snaps;
  for (auto& s : pr.snapshots)
    snaps.push_back(&s);
  std::sort(snaps.begin(), snaps.end(), [](auto a, auto b) { return a->branch < b->branch; });
  for (size_t k = 0; k < snaps.size(); k++) {
    const snapshot_t& s = *snaps[k];
    std::string lh, tr;
    for (int i = (int)s.lhist_len - 1; i >= 0; i--)
      lh += (s.lhist >> i) & 1 ? 'T' : 'N';
    char buf[48];
    for (size_t i = 0; i < s.trace.size(); i++) {
      const ring_entry_t& e = s.trace[i];
      snprintf(buf, sizeof buf, "%s%" PRIx64 ":%c%s", i ? "," : "", e.pc, e.taken ? 'T' : 'N',
               (e.miss_mask >> p) & 1 ? "!" : "");
      tr += buf;
    }
    fprintf(stderr, "bpred-snap name=%s core=%" PRIu32 " k=%zu pc=0x%" PRIx64 " branch=%" PRIu64
            " lhist=%s trace=%s\n", name, core, k + 1, s.pc, s.branch, lh.empty() ? "-" : lh.c_str(),
            tr.c_str());
  }
}
