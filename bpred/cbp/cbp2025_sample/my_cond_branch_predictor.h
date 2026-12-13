#ifndef _PREDICTOR_H_
#define _PREDICTOR_H_

#include <stdlib.h>

struct SampleHist
{
      uint64_t ghist;
      bool tage_pred;
      //
      SampleHist()
      {
          ghist = 0;
      }
};


class SampleCondPredictor
{
        SampleHist active_hist;
        std::unordered_map<uint64_t/*key*/, SampleHist/*val*/> pred_time_histories;
    public:

        SampleCondPredictor (void)
        {
        }

        void setup()
        {
        }

        void terminate()
        {
        }

        // sample function to get unique instruction id
        uint64_t get_unique_inst_id(uint64_t seq_no, uint8_t piece) const
        {
            assert(piece < 16);
            return (seq_no << 4) | (piece & 0x000F);
        }

        bool predict (uint64_t seq_no, uint8_t piece, uint64_t PC, const bool tage_pred)
        {
            active_hist.tage_pred = tage_pred;
            // checkpoint current hist
            pred_time_histories.emplace(get_unique_inst_id(seq_no, piece), active_hist);
            const bool pred_taken = predict_using_given_hist(seq_no, piece, PC, active_hist, true/*pred_time_predict*/);
            return pred_taken;
        }

        bool predict_using_given_hist (uint64_t seq_no, uint8_t piece, uint64_t PC, const SampleHist& hist_to_use, const bool pred_time_predict)
        {
            return hist_to_use.tage_pred;
        }

        void history_update (uint64_t seq_no, uint8_t piece, uint64_t PC, bool taken, uint64_t nextPC)
        {
            active_hist.ghist = active_hist.ghist << 1;
            if(taken)
            {
                active_hist.ghist |= 1;
            }
        }

        // Spike extensions: checkpoints of conditional branches (it tracks no
        // others), kept until commit; see CBP2016_TAGE_SC_L::squash.
        void commit (uint64_t seq_no, uint8_t piece)
        {
            pred_time_histories.erase(get_unique_inst_id(seq_no, piece));
        }
        // flush = false: back to the mispredicted branch's checkpoint, then its
        // real outcome; flush = true: back to the state before the oldest
        // branch at or after this instruction; younger checkpoints dropped.
        void squash (uint64_t seq_no, uint8_t piece, uint64_t PC, bool taken, uint64_t nextPC, bool flush)
        {
            const auto id = get_unique_inst_id(seq_no, piece);
            if (flush) {
                auto oldest = pred_time_histories.end();
                for (auto it = pred_time_histories.begin(); it != pred_time_histories.end(); ++it)
                    if (it->first >= id && (oldest == pred_time_histories.end() || it->first < oldest->first))
                        oldest = it;
                if (oldest != pred_time_histories.end())
                    active_hist = oldest->second;
            } else {
                active_hist = pred_time_histories.at(id);
                history_update(seq_no, piece, PC, taken, nextPC);
            }
            for (auto it = pred_time_histories.begin(); it != pred_time_histories.end();)
                it = (flush ? it->first >= id : it->first > id) ? pred_time_histories.erase(it) : std::next(it);
        }
        void update (uint64_t seq_no, uint8_t piece, uint64_t PC, bool resolveDir, bool predDir, uint64_t nextPC)
        {
            const auto pred_hist_key = get_unique_inst_id(seq_no, piece);
            const auto& pred_time_history = pred_time_histories.at(pred_hist_key);
            update(PC, resolveDir, predDir, nextPC, pred_time_history);
            // Spike: the checkpoint is kept until the branch commits (squashes).
        }

        void update (uint64_t PC, bool resolveDir, bool pred_taken, uint64_t nextPC, const SampleHist& hist_to_use)
        {
        }
};
// =================
// Predictor End
// =================

#endif
static SampleCondPredictor cond_predictor_impl;
