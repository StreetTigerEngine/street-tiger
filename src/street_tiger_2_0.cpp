// ============================================================================
// STREET TIGER 2.0
// Independent C++17 UCI Chess Engine
// Developers: John R. & Coach.
// December 2026
//
// Classical evaluation | Single-threaded search
// Derived from Street Tiger 1.2
//
// Old school engine that plays fun chess.
// ============================================================================

// Historical development notes for Street Tiger 1.2 (derived from 1.1b)
// Changes: bucketed 16-byte TT with eval caching, lazy move picking, capture history,
// cut-node LMR, optional ProbCut (-DUSE_PROBCUT=1), and a richer evaluation (safe mobility,
// king-zone pressure, threats, outposts, connected/backward pawns, drawish-endgame scaling).
// ============================================================================

#include "chess.hpp"
#include "pst.hpp"
#include <algorithm>
#include <iostream>
#include <string>
#include <sstream>
#include <chrono>
#include <vector>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cassert>
#include <thread>
#include <cstring>
#include <array>

using namespace chess; 

#ifndef USE_PROBCUT
#define USE_PROBCUT 0
#endif
#ifndef USE_CUTLMR
#define USE_CUTLMR 1
#endif
#define ENGINE_NAME "Street Tiger 2.0"

namespace LimeTigerConfig {
    constexpr int SHIELD_PENALTY_MULTIPLIER = 10; 
    const std::array<int, 6> PROXIMITY_WEIGHTS = {0, 4, 4, 6, 10, 0}; 
    constexpr int ATTACK_RADIUS_BASE = 12;       
    constexpr int OPEN_FILE_HEAVY_MG = 23;       
    constexpr int OPEN_FILE_HEAVY_EG = 7;        
    constexpr int DANGER_THRESHOLD = 66;         

    constexpr int ROOK_ON_7TH_EG = 33;           
    constexpr int ROOK_BEHIND_PASSED_PAWN = 19;  
    constexpr int TEMPO_BONUS = 9;              
    
    constexpr double TIME_USAGE_PERCENT = 0.90; 
}

// Helper: Mate Score Detection
inline bool is_mate_score(int score) { return score > 9000 || score < -9000; }

// --- Consolidated Bit Utilities ---

// Use this for raw uint64_t operations
inline int popcount(uint64_t b) { return __builtin_popcountll(b); }

// Overload this for chess::Bitboard to keep your code clean
inline int popcount(chess::Bitboard b) { return popcount(b.getBits()); }

// Use this for finding the Least Significant Bit
inline int get_lsb(uint64_t b) { return __builtin_ctzll(b); }

// NEW: pop_lsb — returns index AND clears the bit in one go
// Replaces the manual: idx = ctzll(bits); ...; bits &= bits - 1;
inline int pop_lsb(uint64_t& b) {
    int idx = __builtin_ctzll(b);
    b &= b - 1;
    return idx;
}

const uint64_t FileA_Mask = 0x0101010101010101ULL;
const uint64_t FileH_Mask = 0x8080808080808080ULL;
inline uint64_t file_mask(int file)
{
    return FileA_Mask << file;
}

// ------------------------------------------------------------------
// History gravity: update a history table entry with a bounded bonus
// that decays proportionally to the current magnitude, preventing
// saturation and allowing adaptation as the game progresses.
// ------------------------------------------------------------------
inline void update_history(int& value, int bonus, int limit = 16384)
{
    bonus = std::clamp(bonus, -limit, limit);
    value += bonus - value * std::abs(bonus) / limit;
    value = std::clamp(value, -limit, limit);
}

uint64_t KingShieldMasks[64][2];
uint64_t PawnPassedMask[64][2];
uint64_t PawnSupportMask[64][2];   // adjacent files, own rank and behind (per colour)

void init_king_masks()
{
    for (int sq = 0; sq < 64; ++sq)
    {
        int file = sq & 7;

        // White king shield
        uint64_t w = 0;
        if (sq < 56)
        {
            if (file > 0) w |= 1ULL << (sq + 7);
            w |= 1ULL << (sq + 8);
            if (file < 7) w |= 1ULL << (sq + 9);
        }
        KingShieldMasks[sq][0] = w;

        // Black king shield
        uint64_t b = 0;
        if (sq > 7)
        {
            if (file > 0) b |= 1ULL << (sq - 9);
            b |= 1ULL << (sq - 8);
            if (file < 7) b |= 1ULL << (sq - 7);
        }
        KingShieldMasks[sq][1] = b;
    }
}

void init_pawn_masks()
{
    for (int sq = 0; sq < 64; ++sq)
    {
        int file = sq & 7;
        int rank = sq >> 3;

        int left  = std::max(0, file - 1);
        int right = std::min(7, file + 1);

        // White passed pawn mask
        uint64_t white = 0;
        for (int r = rank + 1; r < 8; ++r)
            for (int f = left; f <= right; ++f)
                white |= 1ULL << (r * 8 + f);
        PawnPassedMask[sq][0] = white;

        // Black passed pawn mask
        uint64_t black = 0;
        for (int r = rank - 1; r >= 0; --r)
            for (int f = left; f <= right; ++f)
                black |= 1ULL << (r * 8 + f);
        PawnPassedMask[sq][1] = black;

        uint64_t sw = 0, sb = 0;
        for (int r = 0; r < 8; ++r)
            for (int f = left; f <= right; ++f) {
                if (f == file) continue;
                if (r <= rank) sw |= 1ULL << (r * 8 + f);
                if (r >= rank) sb |= 1ULL << (r * 8 + f);
            }
        PawnSupportMask[sq][0] = sw;
        PawnSupportMask[sq][1] = sb;
    }
}

inline int king_shield_safety(Board& board, Color us)
{
    const int side = (us == Color::WHITE) ? 0 : 1;   // fixed: masks are [0]=white, [1]=black

    uint64_t pawns =
        board.pieces(PieceType::PAWN, us).getBits();

    uint64_t shield =
        KingShieldMasks[board.kingSq(us).index()][side];

    return (3 - popcount(pawns & shield))
         * LimeTigerConfig::SHIELD_PENALTY_MULTIPLIER;
}

enum NodeType : uint8_t { EXACT, ALPHA, BETA };
constexpr int VALUE_NONE = -32000;

// 16-byte entry: key(8) move(2) score(2) eval(2) depth(1) flags(1)
struct TTEntry {
    uint64_t key   = 0;
    uint16_t move  = 0;
    int16_t  score = 0;
    int16_t  eval  = VALUE_NONE;
    int8_t   depth = -1;
    uint8_t  flags = 0;      // bits 0-1: NodeType, bits 2-7: age
};
// Decoded probe result (field names kept compatible with the search code).
struct TTData {
    Move     best_move = Move::NO_MOVE;
    int      score = 0;
    int      eval  = VALUE_NONE;
    int      depth = -1;
    NodeType type  = EXACT;
};
struct alignas(64) TTBucket { TTEntry e[4]; };

// Hash table is a runtime-sized vector (UCI "Hash" option, default 64 MB).
std::vector<TTBucket> transposition_table;
size_t  tt_size = 0;      // number of buckets
uint8_t tt_age  = 0;

void tt_resize(size_t mb) {
    tt_size = std::max<size_t>(1024, mb * 1024 * 1024 / sizeof(TTBucket));
    transposition_table.assign(tt_size, TTBucket());
}
inline size_t tt_index(uint64_t key) {
    return (size_t)(((unsigned __int128)key * tt_size) >> 64);
}
inline bool tt_probe(uint64_t key, TTData& out) {
    TTBucket& b = transposition_table[tt_index(key)];
    for (int i = 0; i < 4; i++) {
        TTEntry& e = b.e[i];
        if (e.key == key) {
            out.best_move = Move(e.move);
            out.score = e.score; out.eval = e.eval; out.depth = e.depth;
            out.type = (NodeType)(e.flags & 3);
            e.flags = (uint8_t)((e.flags & 3) | ((tt_age & 63) << 2));   // refresh age
            return true;
        }
    }
    return false;
}
inline void tt_store(uint64_t key, Move m, int score, int depth, NodeType t, int ply, int eval = VALUE_NONE) {
    if (score > 9000)       score += ply;      // store mate scores relative to this node
    else if (score < -9000) score -= ply;
    TTBucket& b = transposition_table[tt_index(key)];
    TTEntry* rep = &b.e[0];
    int rep_val = 1 << 30;
    for (int i = 0; i < 4; i++) {
        TTEntry& e = b.e[i];
        if (e.key == key) {
            const int e_age = e.flags >> 2;
            // keep a clearly deeper entry of the same search (qsearch / shallow results must not overwrite it)
            if (depth + 3 < e.depth && e_age == (tt_age & 63)) {
                if (e.eval == VALUE_NONE) e.eval = (int16_t)eval;
                return;
            }
            if (m.move() == Move::NO_MOVE) m = Move(e.move);   // keep the old move
            rep = &e; goto write;
        }
        const int rel_age = ((tt_age & 63) - (e.flags >> 2)) & 63;
        const int val = (e.key == 0) ? -1000 : (e.depth - 4 * rel_age);
        if (val < rep_val) { rep_val = val; rep = &e; }
    }
write:
    rep->key = key; rep->move = m.move(); rep->score = (int16_t)std::clamp(score, -30000, 30000);
    rep->eval = (int16_t)eval;
    rep->depth = (int8_t)std::clamp(depth, -1, 127);
    rep->flags = (uint8_t)((int)t | ((tt_age & 63) << 2));
}

struct PawnHashEntry {
    uint64_t key     = 0;
    int16_t mg_score = 0;
    int16_t eg_score = 0;
    bool    valid    = false;
};

constexpr int PAWN_HASH_SIZE = 1 << 18;
PawnHashEntry pawn_table[PAWN_HASH_SIZE];

struct EvalState {

    int material = 0;

    int mg_pst = 0;
    int eg_pst = 0;

    int phase = 24;

    uint8_t white_bishops = 0;
    uint8_t black_bishops = 0;
};

struct EvalUndo {

    int material;

    int mg_pst;
    int eg_pst;

    int phase;

    uint8_t white_bishops;
    uint8_t black_bishops;
};

EvalState eval_state;

std::atomic<bool>     stop_search(false);
std::atomic<uint64_t> nodes(0);
auto start_time = std::chrono::steady_clock::now();
int  current_move_limit = 0;
constexpr int MAX_PLY = 256;
Move killer_moves[MAX_PLY][2];
int  history[2][64][64]              = {};
int  capture_history[12][64][6]      = {};   // [attacker piece][to][victim type]
// 2.2.51: Continuation history. Learns "after last_move, this reply has
// historically worked well" -- indexed by the previous move's from/to and
// the current move's from/to, same bounded-bonus style as the tables above.
// No piece-type indexing, no multi-ply chaining -- kept intentionally simple.
// Piece-aware continuation history [prev piece][prev to][piece][to]
// (~2.3 MB instead of 64 MB; learns far faster and stays in cache).
int cont_history[12][64][12][64] = {};
int g_root_depth = 0;
inline int piece_idx(Piece p) { return (int)p.type() * 2 + (int)p.color(); }
int  lmr_table[65][65]               = {};

uint64_t game_history[4096]; 
int      game_ply = 0;
Move     move_stack[MAX_PLY];
int      piece_stack[MAX_PLY];
EvalUndo eval_history[MAX_PLY];

bool is_repetition(uint64_t hash, int half_moves) {
    if (half_moves < 2) return false; 
    int start = std::max(0, game_ply - half_moves);
    for (int i = game_ply - 2; i >= start; i -= 2) {
        if (game_history[i] == hash) return true;
    }
    return false;
}

const int SEE_VAL[6]        = {100, 325, 335, 505, 950, 20000};
const int CONTEMPT          = 12;
const int MVV_LVA[6][6] = {
    {15,14,13,12,11,10},{25,24,23,22,21,20},{35,34,33,32,31,30},
    {45,44,43,42,41,40},{55,54,53,52,51,50},{0,0,0,0,0,0}
};

thread_local int local_nodes = 0;
uint64_t max_nodes_limit = 0;
inline void report_nodes_and_check_time() {
    if (++local_nodes >= 2048) {
        nodes.fetch_add(local_nodes, std::memory_order_relaxed);
        local_nodes = 0;
        if (max_nodes_limit && nodes.load(std::memory_order_relaxed) >= max_nodes_limit) stop_search = true;
        long long elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start_time).count();
        if (elapsed > current_move_limit) stop_search = true;
    }
}

inline void flush_local_nodes() {
    if (local_nodes > 0) {
        nodes.fetch_add(local_nodes, std::memory_order_relaxed);
        local_nodes = 0;
    }
}

inline int manhattan(Square a, Square b) {
    return std::abs((int)a.file() - (int)b.file()) + std::abs((int)a.rank() - (int)b.rank());
}

inline int center_distance(Square sq) {
    int file_dist = std::abs(2 * (int)sq.file() - 7) / 2;
    int rank_dist = std::abs(2 * (int)sq.rank() - 7) / 2;
    return file_dist + rank_dist;
}

int game_phase(Board& board);

void init_lmr_table() {
    for (int depth = 0; depth <= 64; depth++) {
        for (int moves = 0; moves <= 64; moves++) {
            if (depth < 2 || moves < 2) { lmr_table[depth][moves] = 0; continue; }
            double r = 0.5 + (std::log((double)depth) * std::log((double)moves)) / 2.25;
            lmr_table[depth][moves] = std::max(0, (int)std::floor(r));
        }
    }
}

int king_safety_bonus(Board& board) {
    int score = 0;
    Square wk = board.kingSq(Color::WHITE);
    bool white_castled = (wk.index() == 6 || wk.index() == 2);
    if (white_castled) score += 45;
    else if (!board.castlingRights().has(Color::WHITE) && center_distance(wk) < 5) score -= 35;
    Square bk = board.kingSq(Color::BLACK);
    bool black_castled = (bk.index() == 62 || bk.index() == 58);
    if (black_castled) score -= 45;
    else if (!board.castlingRights().has(Color::BLACK) && center_distance(bk) < 5) score += 35;
    return score;
}

inline bool pawn_attacks(Square from, Square to, Color color) {
    int df = (to.index() & 7) - (from.index() & 7);
    int dr = (to.index() >> 3) - (from.index() >> 3);

    if (color == Color::WHITE)
        return dr == 1 && (df == 1 || df == -1);
    return dr == -1 && (df == 1 || df == -1);
}

inline bool knight_attacks(Square from, Square to) {
    int df = std::abs((from.index() & 7) - (to.index() & 7));
    int dr = std::abs((from.index() >> 3) - (to.index() >> 3));
    return (df == 1 && dr == 2) || (df == 2 && dr == 1);
}

inline bool king_attacks(Square from, Square to) {
    int df = std::abs((from.index() & 7) - (to.index() & 7));
    int dr = std::abs((from.index() >> 3) - (to.index() >> 3));
    return df <= 1 && dr <= 1 && (df + dr > 0);
}

inline bool ray_attacks(int from, int to, uint64_t occupied) {
    int ff = from & 7, fr = from >> 3;
    int tf = to & 7, tr = to >> 3;

    int df = tf - ff, dr = tr - fr;

    if (!((dr == 0 && df != 0) ||
          (df == 0 && dr != 0) ||
          (std::abs(df) == std::abs(dr) && df != 0)))
        return false;

    int sf = (df == 0) ? 0 : (df > 0 ? 1 : -1);
    int sr = (dr == 0) ? 0 : (dr > 0 ? 1 : -1);

    int sq = from + sr * 8 + sf;
    while (sq != to) {
        if (occupied & (1ULL << sq)) return false;
        sq += sr * 8 + sf;
    }

    return true;
}
// Returns the square containing the captured piece.
// For en passant, the captured pawn is not on the destination square.
inline Square captured_square(Board& board, Move move)
{
    if (move.typeOf() == Move::ENPASSANT) {
        int offset = (board.at(move.from()).color() == Color::WHITE)
                   ? -8 : 8;
        return Square(move.to().index() + offset);
    }

    return move.to();
}

// Value lookup that is safe for PieceType::NONE.
inline int piece_value(PieceType pt) { return ((int)pt < 6) ? SEE_VAL[(int)pt] : 0; }

// Static exchange evaluation (swap algorithm, x-ray aware, bitboard based).
// Returns the material outcome for the side making `move` on its destination
// square assuming both sides recapture with their least valuable attacker and
// either side may stop at any time (except the initial capture itself).
int see(Board& board, Move move) {
    const Square to = move.to();
    const int to_idx = to.index();
    const Piece mover = board.at(move.from());
    const Color stm = mover.color();

    uint64_t occ = board.occ().getBits();
    int gain[34];
    int d = 0;

    if (move.typeOf() == Move::ENPASSANT) {
        gain[0] = SEE_VAL[(int)PieceType::PAWN];
        occ &= ~(1ULL << captured_square(board, move).index());
    } else {
        gain[0] = piece_value(board.at(to).type());
    }
    int cur_val = SEE_VAL[(int)mover.type()];
    if (move.typeOf() == Move::PROMOTION) {
        gain[0] += SEE_VAL[(int)move.promotionType()] - SEE_VAL[(int)PieceType::PAWN];
        cur_val  = SEE_VAL[(int)move.promotionType()];
    }

    occ &= ~(1ULL << move.from().index());

    const uint64_t pawns[2]   = { board.pieces(PieceType::PAWN,   Color::WHITE).getBits(),  board.pieces(PieceType::PAWN,   Color::BLACK).getBits() };
    const uint64_t knights    = board.pieces(PieceType::KNIGHT).getBits();
    const uint64_t kings      = board.pieces(PieceType::KING).getBits();
    const uint64_t bishops_q  = board.pieces(PieceType::BISHOP).getBits() | board.pieces(PieceType::QUEEN).getBits();
    const uint64_t rooks_q    = board.pieces(PieceType::ROOK).getBits()   | board.pieces(PieceType::QUEEN).getBits();
    const uint64_t bishops    = board.pieces(PieceType::BISHOP).getBits();
    const uint64_t rooks      = board.pieces(PieceType::ROOK).getBits();
    const uint64_t queens     = board.pieces(PieceType::QUEEN).getBits();
    const uint64_t side_occ[2] = { board.us(Color::WHITE).getBits(), board.us(Color::BLACK).getBits() };

    const uint64_t kn_att = attacks::knight(to).getBits();
    const uint64_t ki_att = attacks::king(to).getBits();
    const uint64_t pw_att[2] = { attacks::pawn(Color::BLACK, to).getBits(),    // squares from which a WHITE pawn hits 'to'
                                 attacks::pawn(Color::WHITE, to).getBits() };  // ... a BLACK pawn

    auto attackers_to = [&](uint64_t o) -> uint64_t {
        return (pw_att[0] & pawns[0]) | (pw_att[1] & pawns[1])
             | (kn_att & knights) | (ki_att & kings)
             | (attacks::bishop(to, Bitboard(o)).getBits() & bishops_q)
             | (attacks::rook(to, Bitboard(o)).getBits()   & rooks_q);
    };

    uint64_t attackers = attackers_to(occ) & occ;
    Color side = ~stm;

    while (true) {
        uint64_t mine = attackers & side_occ[(int)side];
        if (!mine) break;

        // least valuable attacker
        uint64_t bb; int pt;
        if      ((bb = mine & pawns[(int)side]))  pt = 0;
        else if ((bb = mine & knights))           pt = 1;
        else if ((bb = mine & bishops))           pt = 2;
        else if ((bb = mine & rooks))             pt = 3;
        else if ((bb = mine & queens))            pt = 4;
        else { bb = mine & kings;                 pt = 5; }

        ++d;
        gain[d] = cur_val - gain[d - 1];

        // a king may not capture into remaining defenders
        if (pt == 5 && (attackers & ~bb & side_occ[(int)~side] & occ)) { --d; break; }

        uint64_t from_bit = bb & (~bb + 1);
        occ &= ~from_bit;
        // x-rays: pieces behind the capturer may now see the square
        if (pt == 0 || pt == 2 || pt == 4) attackers |= attacks::bishop(to, Bitboard(occ)).getBits() & bishops_q;
        if (pt == 3 || pt == 4)            attackers |= attacks::rook(to, Bitboard(occ)).getBits()   & rooks_q;
        attackers &= occ;

        cur_val = SEE_VAL[pt];
        side = ~side;
    }

    // gain[1..d] are all real recaptures here, so resolve all of them.
    for (int k = d; k > 0; --k)
        gain[k - 1] = -std::max(-gain[k - 1], gain[k]);

    return gain[0];
}

// ---------------------------------------------------------
// Fast PST lookup
// ---------------------------------------------------------

// The tables in pst.hpp are written rank-8-first (visual order) while the
// board uses a1=0. White therefore indexes with sq^56; Black (whose "own"
// perspective is the vertical mirror) indexes with sq directly.
inline int pst_idx(Color c, int sq) { return c == Color::WHITE ? (sq ^ 56) : sq; }

inline int mg_pst(PieceType pt, int idx)
{
    // PieceType::underlying is PAWN=0, KNIGHT=1, BISHOP=2, ROOK=3, QUEEN=4,
    // KING=5 (NONE=6, never passed here). The table below must be indexed
    // 0-based against that directly -- no leading placeholder entry.
    static constexpr const int* MG_TABLES[] =
    {
        PAWN_PST,
        KNIGHT_PST,
        BISHOP_PST,
        ROOK_PST,
        QUEEN_PST,
        KING_MID_PST
    };

    return MG_TABLES[(int)pt][idx];
}

inline int eg_pst(PieceType pt, int idx)
{
    static constexpr const int* EG_TABLES[] =
    {
        PAWN_PST,
        KNIGHT_PST,
        BISHOP_PST,
        ROOK_PST,
        QUEEN_PST,
        KING_END_PST
    };

    return EG_TABLES[(int)pt][idx];
}

// ---------------------------------------------------------
// Incremental Evaluation State
// ---------------------------------------------------------

EvalState init_eval_state(Board& board)
{
    EvalState st;

    st.material = 0;
    st.mg_pst = 0;
    st.eg_pst = 0;

    st.phase = 0;

    for(int i = 0; i < 64; i++)
    {
        Piece p = board.at(Square(i));

        if(p.type() == PieceType::NONE)
            continue;


        int sign =
            p.color() == Color::WHITE ? 1 : -1;


        st.material +=
            sign * SEE_VAL[(int)p.type()];


        int idx = pst_idx(p.color(), i);

        st.mg_pst +=
            sign * mg_pst(p.type(), idx);

        st.eg_pst +=
            sign * eg_pst(p.type(), idx);


        if(p.type() == PieceType::BISHOP)
        {
            if(p.color() == Color::WHITE)
                st.white_bishops++;
            else
                st.black_bishops++;
        }


        if (p.type() == PieceType::KNIGHT || p.type() == PieceType::BISHOP)
            st.phase += 1;
        else if (p.type() == PieceType::ROOK)
            st.phase += 2;
        else if (p.type() == PieceType::QUEEN)
            st.phase += 4;
    }


    st.phase = std::min(24, st.phase);

    return st;
}

// Incremental update on make(): call BEFORE board.makeMove(m).
// Snapshots the current EvalState into eval_history[ply] for later restore,
// then applies the delta for moving piece / capture / promotion / castling rook.
void update_eval_make(Board& board, Move m, EvalState& st, int ply)
{
    eval_history[ply] =
    {
        st.material,
        st.mg_pst,
        st.eg_pst,
        st.phase,
        st.white_bishops,
        st.black_bishops
    };

    Piece  piece = board.at(m.from());
    Color  color = piece.color();
    int    sign  = (color == Color::WHITE) ? 1 : -1;

    int from = m.from().index();
    int to   = m.to().index();

    bool is_promotion = (m.typeOf() == Move::PROMOTION);
    bool is_enpassant = (m.typeOf() == Move::ENPASSANT);
    bool is_castling  = (m.typeOf() == Move::CASTLING);

    PieceType moving_type = piece.type();

    // ---- Moving piece PST ----
    // (For promotions the pawn simply leaves 'from'; the promoted piece's
    //  PST contribution at 'to' is added in the Promotion section below.)
    st.mg_pst -= sign * mg_pst(moving_type, pst_idx(color, from));
    st.eg_pst -= sign * eg_pst(moving_type, pst_idx(color, from));

    if (!is_promotion)
    {
        // Castling is encoded king-to-rook; the king finishes on c/g, not a/h.
        const int pst_to = is_castling
            ? Square::castling_king_square(to > from, color).index()
            : to;
        st.mg_pst += sign * mg_pst(moving_type, pst_idx(color, pst_to));
        st.eg_pst += sign * eg_pst(moving_type, pst_idx(color, pst_to));
    }

    // ---- Capture ----
    if (board.isCapture(m))
    {
        int victim_idx = is_enpassant
            ? (color == Color::WHITE ? to - 8 : to + 8)
            : to;

        Piece      victim       = board.at(Square(victim_idx));
        Color      victim_color = victim.color();
        int        victim_sign  = (victim_color == Color::WHITE) ? 1 : -1;
        PieceType  victim_type  = victim.type();

        st.material -= victim_sign * SEE_VAL[(int)victim_type];

        st.mg_pst -= victim_sign * mg_pst(victim_type, pst_idx(victim_color, victim_idx));
        st.eg_pst -= victim_sign * eg_pst(victim_type, pst_idx(victim_color, victim_idx));

        if (victim_type == PieceType::BISHOP)
        {
            if (victim_color == Color::WHITE) st.white_bishops--;
            else                              st.black_bishops--;
        }

        if (victim_type == PieceType::KNIGHT || victim_type == PieceType::BISHOP)
            st.phase = std::max(0, st.phase - 1);
        else if (victim_type == PieceType::ROOK)
            st.phase = std::max(0, st.phase - 2);
        else if (victim_type == PieceType::QUEEN)
            st.phase = std::max(0, st.phase - 4);
    }

    // ---- Promotion ----
    if (is_promotion)
    {
        PieceType promo_type = m.promotionType();

        st.material -= sign * SEE_VAL[(int)PieceType::PAWN];
        st.material += sign * SEE_VAL[(int)promo_type];

        st.mg_pst += sign * mg_pst(promo_type, pst_idx(color, to));
        st.eg_pst += sign * eg_pst(promo_type, pst_idx(color, to));

        if (promo_type == PieceType::BISHOP)
        {
            if (color == Color::WHITE) st.white_bishops++;
            else                       st.black_bishops++;
        }

        if (promo_type == PieceType::KNIGHT || promo_type == PieceType::BISHOP)
            st.phase = std::min(24, st.phase + 1);
        else if (promo_type == PieceType::ROOK)
            st.phase = std::min(24, st.phase + 2);
        else if (promo_type == PieceType::QUEEN)
            st.phase = std::min(24, st.phase + 4);
    }

    // ---- Castling: rook also moves (king PST already handled above) ----
    if (is_castling)
    {
        bool kingside = to > from;
        int  rook_from, rook_to;

        if (color == Color::WHITE) { rook_from = kingside ? 7  : 0;  rook_to = kingside ? 5  : 3;  }
        else                       { rook_from = kingside ? 63 : 56; rook_to = kingside ? 61 : 59; }

        st.mg_pst -= sign * mg_pst(PieceType::ROOK, pst_idx(color, rook_from));
        st.eg_pst -= sign * eg_pst(PieceType::ROOK, pst_idx(color, rook_from));

        st.mg_pst += sign * mg_pst(PieceType::ROOK, pst_idx(color, rook_to));
        st.eg_pst += sign * eg_pst(PieceType::ROOK, pst_idx(color, rook_to));
    }
}

// Incremental restore on unmake(): call AFTER board.unmakeMove(m).
void update_eval_unmake(EvalState& st, int ply)
{
    st.material = eval_history[ply].material;

    st.mg_pst = eval_history[ply].mg_pst;
    st.eg_pst = eval_history[ply].eg_pst;

    st.phase = eval_history[ply].phase;

    st.white_bishops = eval_history[ply].white_bishops;
    st.black_bishops = eval_history[ply].black_bishops;
}

struct MatSig
{
    int wP, wN, wB, wR, wQ;
    int bP, bN, bB, bR, bQ;
};

inline MatSig get_material(Board& board)
{
    return
    {
        (int)board.pieces(PieceType::PAWN,   Color::WHITE).count(),
        (int)board.pieces(PieceType::KNIGHT, Color::WHITE).count(),
        (int)board.pieces(PieceType::BISHOP, Color::WHITE).count(),
        (int)board.pieces(PieceType::ROOK,   Color::WHITE).count(),
        (int)board.pieces(PieceType::QUEEN,  Color::WHITE).count(),

        (int)board.pieces(PieceType::PAWN,   Color::BLACK).count(),
        (int)board.pieces(PieceType::KNIGHT, Color::BLACK).count(),
        (int)board.pieces(PieceType::BISHOP, Color::BLACK).count(),
        (int)board.pieces(PieceType::ROOK,   Color::BLACK).count(),
        (int)board.pieces(PieceType::QUEEN,  Color::BLACK).count()
    };
}

// ---------------------------------------------------------
// Specialized Endgame Detection
// ---------------------------------------------------------

enum EndgameType {
    EG_NONE,
    EG_KQK,
    EG_KRK,
    EG_KBNK,
    EG_KBBK,
    EG_KPK
};

EndgameType detect_endgame(const MatSig& m)
{
    // ---------------------------------------------------------
    // KQ vs K (exact material only)
    // ---------------------------------------------------------

    // White: KQ vs K
    if (m.wQ == 1 &&
        m.wP == 0 &&
        m.wR == 0 &&
        m.wB == 0 &&
        m.wN == 0 &&
        m.bP == 0 &&
        m.bQ == 0 &&
        m.bR == 0 &&
        m.bB == 0 &&
        m.bN == 0)
        return EG_KQK;

    // Black: KQ vs K
    if (m.bQ == 1 &&
        m.bP == 0 &&
        m.bR == 0 &&
        m.bB == 0 &&
        m.bN == 0 &&
        m.wP == 0 &&
        m.wQ == 0 &&
        m.wR == 0 &&
        m.wB == 0 &&
        m.wN == 0)
        return EG_KQK;

    // ---------------------------------------------------------
    // KR vs K (exact material only)
    // ---------------------------------------------------------

    // White: KR vs K
    if (m.wR == 1 &&
        m.wP == 0 &&
        m.wQ == 0 &&
        m.wB == 0 &&
        m.wN == 0 &&
        m.bP == 0 &&
        m.bQ == 0 &&
        m.bR == 0 &&
        m.bB == 0 &&
        m.bN == 0)
        return EG_KRK;

    // Black: KR vs K
    if (m.bR == 1 &&
        m.bP == 0 &&
        m.bQ == 0 &&
        m.bB == 0 &&
        m.bN == 0 &&
        m.wP == 0 &&
        m.wQ == 0 &&
        m.wR == 0 &&
        m.wB == 0 &&
        m.wN == 0)
        return EG_KRK;

    // ---------------------------------------------------------
    // KBN vs K
    // ---------------------------------------------------------

    if ((m.wB == 1 && m.wN == 1 && m.wQ == 0 && m.wR == 0 && m.wP == 0 &&
         m.bQ == 0 && m.bR == 0 && m.bB == 0 && m.bN == 0 && m.bP == 0) ||

        (m.bB == 1 && m.bN == 1 && m.bQ == 0 && m.bR == 0 && m.bP == 0 &&
         m.wQ == 0 && m.wR == 0 && m.wB == 0 && m.wN == 0 && m.wP == 0))
        return EG_KBNK;

    // ---------------------------------------------------------
    // KBB vs K
    // ---------------------------------------------------------

    if ((m.wB == 2 && m.wQ == 0 && m.wR == 0 && m.wN == 0 && m.wP == 0 &&
         m.bQ == 0 && m.bR == 0 && m.bB == 0 && m.bN == 0 && m.bP == 0) ||

        (m.bB == 2 && m.bQ == 0 && m.bR == 0 && m.bN == 0 && m.bP == 0 &&
         m.wQ == 0 && m.wR == 0 && m.wB == 0 && m.wN == 0 && m.wP == 0))
        return EG_KBBK;

    // ---------------------------------------------------------
    // KP vs K
    // ---------------------------------------------------------

    if ((m.wP == 1 && m.wQ == 0 && m.wR == 0 && m.wB == 0 && m.wN == 0 &&
         m.bQ == 0 && m.bR == 0 && m.bB == 0 && m.bN == 0 && m.bP == 0) ||

        (m.bP == 1 && m.bQ == 0 && m.bR == 0 && m.bB == 0 && m.bN == 0 &&
         m.wQ == 0 && m.wR == 0 && m.wB == 0 && m.wN == 0 && m.wP == 0))
        return EG_KPK;

    return EG_NONE;
}


// ---------------------------------------------------------
// Endgame Knowledge (clean router version)
// ---------------------------------------------------------

int endgame_knowledge(Board& board, const MatSig& m)
{
    Square wk = board.kingSq(Color::WHITE);
    Square bk = board.kingSq(Color::BLACK);

    auto mop_up = [&](bool white_wins) -> int
    {
        Square losing  = white_wins ? bk : wk;
        Square winning = white_wins ? wk : bk;

        return center_distance(losing) * 20
             + (14 - manhattan(winning, losing)) * 10;
    };

    switch (detect_endgame(m))
    {
        case EG_KQK:
{
    bool white_wins = (m.wQ == 1);

    Square wk = board.kingSq(Color::WHITE);
    Square bk = board.kingSq(Color::BLACK);

    Square losing  = white_wins ? bk : wk;
    Square winning = white_wins ? wk : bk;

    int dist = manhattan(wk, bk);

    // --- NEW: boxing pressure ---
    int lf = losing.file();
    int lr = losing.rank();

    int edge_dist = std::min({
        lf, 7 - lf,
        lr, 7 - lr
    });

    // Edge penalty decreases toward confinement. Preserve the original
    // central reference: edge_dist == 3 still subtracts 240 cp.
    int box_pressure = (edge_dist + 1) * 60;

    // progressive mate tightening
    int base = 6000
             - dist * 40
             - box_pressure;

    int mop = mop_up(white_wins);

    return white_wins
        ? base + mop
        : -(base + mop);
}

        case EG_KRK:
        {
            bool white_wins = (m.wR == 1);

            if (white_wins)
            {
                int edge = std::min({
                    (int)bk.rank(),
                    7 - (int)bk.rank(),
                    (int)bk.file(),
                    7 - (int)bk.file()
                });

                return 500 + (3 - edge) * 30 + mop_up(true);
            }
            else
            {
                int edge = std::min({
                    (int)wk.rank(),
                    7 - (int)wk.rank(),
                    (int)wk.file(),
                    7 - (int)wk.file()
                });

                return -(500 + (3 - edge) * 30 + mop_up(false));
            }
        }

        case EG_KBNK:
        {
            // Drive the defending king to a corner of the bishop's colour.
            bool white_wins = (m.wB == 1);
            Square losing  = white_wins ? bk : wk;
            Square winning = white_wins ? wk : bk;
            uint64_t bb = board.pieces(PieceType::BISHOP, white_wins ? Color::WHITE : Color::BLACK).getBits();
            int bsq = get_lsb(bb);
            bool dark = (((bsq & 7) + (bsq >> 3)) & 1) == 0;
            Square c1 = Square(dark ? 0 : 7), c2 = Square(dark ? 63 : 56);
            int d = std::min(manhattan(losing, c1), manhattan(losing, c2));
            int sc = 3000 + (14 - d) * 60 + (14 - manhattan(winning, losing)) * 10;
            return white_wins ? sc : -sc;
        }

        case EG_KBBK:
        {
            bool white_wins = (m.wB == 2);
            int sc = 2000 + mop_up(white_wins);
            return white_wins ? sc : -sc;
        }

        case EG_KPK:
        default:
            return 0;
    }
}

inline bool is_passed_white(int sq, uint64_t bp)
{
    return (bp & PawnPassedMask[sq][0]) == 0;
}

inline bool is_passed_black(int sq, uint64_t wp)
{
    return (wp & PawnPassedMask[sq][1]) == 0;
}

struct PawnScoreSplit { int mg; int eg; };
PawnScoreSplit compute_passed_pawn_bonus(Board& board) {
    int mg_bonus = 0, eg_bonus = 0;
    uint64_t wp = board.pieces(PieceType::PAWN, Color::WHITE).getBits();
    uint64_t bp = board.pieces(PieceType::PAWN, Color::BLACK).getBits();
    
    auto is_blocked = [&](int sq, Color side) {
        int push = (side == Color::WHITE) ? 8 : -8;
        return (board.occ().getBits() & (1ULL << (sq + push))) != 0;
    };

    uint64_t w_passed_mask = 0;
    uint64_t b_passed_mask = 0;
    
        uint64_t bits = wp;
    while (bits) {
        int i = pop_lsb(bits);
        if (is_passed_white(i, bp)) w_passed_mask |= (1ULL << i);
    }
        bits = bp;
    while (bits) {
        int i = pop_lsb(bits);
        if (is_passed_black(i, wp)) b_passed_mask |= (1ULL << i);
    }

    static const int connected_bonus[8] = { 0, 0, 5, 10, 20, 35, 60, 0 };

        bits = wp;
    while (bits) {
        int i = pop_lsb(bits); int rank = i >> 3; int file = i & 7;
        if (w_passed_mask & (1ULL << i)) {
            int base = 20 + rank * 15;
            uint64_t adj_files = 0;
            if (file > 0) adj_files |= (FileA_Mask << (file - 1));
            if (file < 7) adj_files |= (FileA_Mask << (file + 1));
            uint64_t adjacent_passers = adj_files & w_passed_mask;
            bool is_connected = false;
            
            // INNER LOOP — also convert this one
            while (adjacent_passers) {
                int neighbor_sq = pop_lsb(adjacent_passers);
                if (std::abs(rank - (neighbor_sq >> 3)) <= 1) { 
                    is_connected = true;
                    break;
                }
            }
            
            if (is_connected) base += connected_bonus[rank]; 
            mg_bonus += base; eg_bonus += base;
        }
    }

           bits = bp;
    while (bits) {
        int i = pop_lsb(bits); int rank = 7 - (i >> 3); int file = i & 7;
        if (b_passed_mask & (1ULL << i)) {
            int base = 20 + rank * 15;
            uint64_t adj_files = 0;
            if (file > 0) adj_files |= (FileA_Mask << (file - 1));
            if (file < 7) adj_files |= (FileA_Mask << (file + 1));
            uint64_t adjacent_passers = adj_files & b_passed_mask;
            bool is_connected = false;
            while (adjacent_passers) {
                int neighbor_sq = pop_lsb(adjacent_passers);
                if (std::abs((i >> 3) - (neighbor_sq >> 3)) <= 1) { 
                    is_connected = true;
                    break;
                }
            }
            if (is_connected) base += connected_bonus[rank]; 
            mg_bonus -= base; eg_bonus -= base;
        }
    }
    return {mg_bonus, eg_bonus};
}

int pawn_structure_bonus(Board& board) {
    int score = 0;

    uint64_t w = board.pieces(PieceType::PAWN, Color::WHITE).getBits();
    uint64_t b = board.pieces(PieceType::PAWN, Color::BLACK).getBits();

    uint64_t ww = w;
    while (ww) {
        int sq = pop_lsb(ww);
        int file = sq & 7;

        // Doubled pawns
        if (w & (FileA_Mask << file) & ~(1ULL << sq))
            score -= 10;

        // Isolated pawns
        uint64_t adj = 0;
        if (file > 0) adj |= (FileA_Mask << (file - 1));
        if (file < 7) adj |= (FileA_Mask << (file + 1));

        if ((w & adj) == 0)
            score -= 12;
    }

    uint64_t bb = b;
    while (bb) {
        int sq = pop_lsb(bb);
        int file = sq & 7;

        // Doubled pawns
        if (b & (FileA_Mask << file) & ~(1ULL << sq))
            score += 10;

        // Isolated pawns
        uint64_t adj = 0;
        if (file > 0) adj |= (FileA_Mask << (file - 1));
        if (file < 7) adj |= (FileA_Mask << (file + 1));

        if ((b & adj) == 0)
            score += 12;
    }

    return score;
}

inline int nearest_manhattan_to_pawns(Bitboard pawns, Square king) {
    int best = 8;
    uint64_t bits = pawns.getBits();
    while (bits) {
        int sq = pop_lsb(bits);
        best = std::min(best, manhattan(king, Square(sq)));
    }
    return best;
}

int mobility_eval(Board& board, int phase) {
    const int knight_cap = 6, bishop_cap = 7, rook_cap = 6, queen_cap = 8;
    const int knight_w = ((2 * phase + 1 * (24 - phase)) * 2) / 24; 
    const int bishop_w = ((2 * phase + 1 * (24 - phase)) * 2) / 24; 
    const int rook_w   = 2;                                     
    const int queen_w  = (1 * (24 - phase) * 2) / 24;                      
    int score = 0;
    Bitboard occ = board.occ();
    for (Color side : {Color::WHITE, Color::BLACK}) {
        int side_score = 0;
        Bitboard own_occ = board.pieces(PieceType::PAWN, side) | 
                           board.pieces(PieceType::KNIGHT, side) | 
                           board.pieces(PieceType::BISHOP, side) | 
                           board.pieces(PieceType::ROOK, side) | 
                           board.pieces(PieceType::QUEEN, side) | 
                           board.pieces(PieceType::KING, side);
        uint64_t knights = board.pieces(PieceType::KNIGHT, side).getBits();
        while (knights) {
            int sq = pop_lsb(knights);
            side_score += std::min(knight_cap, popcount(attacks::knight(Square(sq)) & ~own_occ)) * knight_w;
        }
        uint64_t bishops = board.pieces(PieceType::BISHOP, side).getBits();
        while (bishops) {
            int sq = pop_lsb(bishops);
            side_score += std::min(bishop_cap, popcount(attacks::bishop(Square(sq), occ) & ~own_occ)) * bishop_w;
        }
        uint64_t rooks = board.pieces(PieceType::ROOK, side).getBits();
        while (rooks) {
            int sq = pop_lsb(rooks);
            side_score += std::min(rook_cap, popcount(attacks::rook(Square(sq), occ) & ~own_occ)) * rook_w;
        }
        uint64_t queens = board.pieces(PieceType::QUEEN, side).getBits();
        while (queens) {
            int sq = pop_lsb(queens);
            side_score += std::min(queen_cap, popcount(attacks::queen(Square(sq), occ) & ~own_occ)) * queen_w;
        }
        score += (side == Color::WHITE) ? side_score : -side_score;
    }
    return score;
}

inline uint64_t fill_down(uint64_t x) { x |= x >> 8; x |= x >> 16; x |= x >> 32; return x; }
inline uint64_t fill_up(uint64_t x)   { x |= x << 8; x |= x << 16; x |= x << 32; return x; }
inline uint64_t pawn_attacks_bb(uint64_t p, int c) {
    return c == 0 ? (((p & ~FileA_Mask) << 7) | ((p & ~FileH_Mask) << 9))
                  : (((p & ~FileA_Mask) >> 9) | ((p & ~FileH_Mask) >> 7));
}

// Pawn-structure terms that are cached in the pawn hash: connected (supported /
// phalanx) pawns and backward pawns.
PawnScoreSplit pawn_extra_bonus(uint64_t wp, uint64_t bp)
{
    static const int conn[8] = { 0, 0, 3, 5, 9, 17, 30, 0 };
    const uint64_t pawns[2]    = { wp, bp };
    const uint64_t pawn_att[2] = { pawn_attacks_bb(wp, 0), pawn_attacks_bb(bp, 1) };
    int mg = 0, eg = 0;
    for (int c = 0; c < 2; ++c)
    {
        const int sign = (c == 0) ? 1 : -1;
        const uint64_t own = pawns[c];
        uint64_t bits = own;
        while (bits)
        {
            const int sq = pop_lsb(bits);
            const int r  = (c == 0) ? (sq >> 3) : 7 - (sq >> 3);
            const uint64_t bit = 1ULL << sq;
            const bool supp = (pawn_att[c] & bit) != 0;
            const uint64_t neigh = ((bit << 1) & ~FileA_Mask) | ((bit >> 1) & ~FileH_Mask);
            const bool phalanx = (own & neigh) != 0;
            if (supp || phalanx)
            {
                int v = conn[r];
                if (phalanx) v += v / 2;
                if (supp)    v += 3;
                mg += sign * v;
                eg += sign * (v * (r + 1)) / 5;
            }
            else
            {
                const int file = sq & 7;
                uint64_t adj = 0;
                if (file > 0) adj |= FileA_Mask << (file - 1);
                if (file < 7) adj |= FileA_Mask << (file + 1);
                if ((own & adj) && !(own & PawnSupportMask[sq][c]))
                {
                    const int stop = (c == 0) ? sq + 8 : sq - 8;
                    if (pawn_att[1 - c] & (1ULL << stop)) { mg -= sign * 9; eg -= sign * 12; }
                }
            }
        }
    }
    return { mg, eg };
}

// Piece-activity terms: safe mobility, outposts, king-zone attack pressure and threats.
PawnScoreSplit eval_pieces(Board& board)
{
    const uint64_t occ = board.occ().getBits();
    const uint64_t pawns[2] = { board.pieces(PieceType::PAWN, Color::WHITE).getBits(),
                                board.pieces(PieceType::PAWN, Color::BLACK).getBits() };
    const uint64_t pawn_att[2] = { pawn_attacks_bb(pawns[0], 0), pawn_attacks_bb(pawns[1], 1) };
    // squares that enemy pawns can attack now or after advancing (outposts must avoid these)
    const uint64_t pawn_span[2] = { fill_up(pawn_att[0]), fill_down(pawn_att[1]) };
    int mg = 0, eg = 0;

    for (int c = 0; c < 2; ++c)
    {
        const Color us   = (c == 0) ? Color::WHITE : Color::BLACK;
        const Color them = (c == 0) ? Color::BLACK : Color::WHITE;
        const int sign = (c == 0) ? 1 : -1;
        const int e = 1 - c;
        const int ksq_them = board.kingSq(them).index();
        const int ksq_us   = board.kingSq(us).index();
        const uint64_t zone = attacks::king(Square(ksq_them)).getBits() | (1ULL << ksq_them);
        const uint64_t area = ~(pawns[c] | (1ULL << ksq_us) | pawn_att[e]);
        int attackers = 0, weight = 0, ring = 0;
        int smg = 0, seg = 0;
        uint64_t minor_att = 0, rook_att = 0;

        uint64_t b = board.pieces(PieceType::KNIGHT, us).getBits();
        while (b)
        {
            const int sq = pop_lsb(b);
            const uint64_t att = attacks::knight(Square(sq)).getBits();
            minor_att |= att;
            const int m = popcount(att & area);
            smg += (m - 4) * 4; seg += (m - 4) * 4;
            if (att & zone) { attackers++; weight += 2; ring += popcount(att & zone); }
            const int rr = (c == 0) ? (sq >> 3) : 7 - (sq >> 3);
            if (rr >= 3 && rr <= 5 && ((pawn_att[c] >> sq) & 1) && !((pawn_span[e] >> sq) & 1))
            { smg += 22; seg += 12; }
        }
        b = board.pieces(PieceType::BISHOP, us).getBits();
        while (b)
        {
            const int sq = pop_lsb(b);
            const uint64_t att = attacks::bishop(Square(sq), Bitboard(occ)).getBits();
            minor_att |= att;
            const int m = popcount(att & area);
            smg += (m - 6) * 4; seg += (m - 6) * 5;
            if (att & zone) { attackers++; weight += 2; ring += popcount(att & zone); }
            const int rr = (c == 0) ? (sq >> 3) : 7 - (sq >> 3);
            if (rr >= 3 && rr <= 5 && ((pawn_att[c] >> sq) & 1) && !((pawn_span[e] >> sq) & 1))
            { smg += 10; seg += 6; }
        }
        b = board.pieces(PieceType::ROOK, us).getBits();
        while (b)
        {
            const int sq = pop_lsb(b);
            const uint64_t att = attacks::rook(Square(sq), Bitboard(occ)).getBits();
            rook_att |= att;
            const int m = popcount(att & area);
            smg += (m - 6) * 2; seg += (m - 6) * 4;
            if (att & zone) { attackers++; weight += 3; ring += popcount(att & zone); }
        }
        b = board.pieces(PieceType::QUEEN, us).getBits();
        const bool has_queen = (b != 0);
        while (b)
        {
            const int sq = pop_lsb(b);
            const uint64_t att = attacks::queen(Square(sq), Bitboard(occ)).getBits();
            const int m = std::min(18, popcount(att & area));
            smg += (m - 10) * 1; seg += (m - 10) * 3;
            if (att & zone) { attackers++; weight += 5; ring += popcount(att & zone); }
        }

        // king-zone pressure (needs at least two attacking pieces)
        if (attackers >= 2)
        {
            int units = weight + ring;
            if (!has_queen) units = units * 2 / 3;
            smg += std::min(units * units / 4, 300);
        }

        // threats against enemy pieces
        const uint64_t en_minor = board.pieces(PieceType::KNIGHT, them).getBits() | board.pieces(PieceType::BISHOP, them).getBits();
        const uint64_t en_rook  = board.pieces(PieceType::ROOK, them).getBits();
        const uint64_t en_queen = board.pieces(PieceType::QUEEN, them).getBits();
        smg += popcount(pawn_att[c] & en_minor) * 24; seg += popcount(pawn_att[c] & en_minor) * 20;
        smg += popcount(pawn_att[c] & en_rook)  * 36; seg += popcount(pawn_att[c] & en_rook)  * 30;
        smg += popcount(pawn_att[c] & en_queen) * 44; seg += popcount(pawn_att[c] & en_queen) * 36;
        smg += popcount(minor_att & en_rook)    * 22; seg += popcount(minor_att & en_rook)    * 18;
        smg += popcount(minor_att & en_queen)   * 30; seg += popcount(minor_att & en_queen)   * 24;
        smg += popcount(rook_att  & en_queen)   * 24; seg += popcount(rook_att  & en_queen)   * 20;

        mg += sign * smg; eg += sign * seg;
    }
    return { mg, eg };
}

// Scale the evaluation of drawish endings (opposite bishops, no-pawn small edges).
int scale_endgame(Board& board, int score)
{
    const uint64_t wp = board.pieces(PieceType::PAWN, Color::WHITE).getBits();
    const uint64_t bp = board.pieces(PieceType::PAWN, Color::BLACK).getBits();
    const int wn = (int)board.pieces(PieceType::KNIGHT, Color::WHITE).count();
    const int bn = (int)board.pieces(PieceType::KNIGHT, Color::BLACK).count();
    const int wb = (int)board.pieces(PieceType::BISHOP, Color::WHITE).count();
    const int bb = (int)board.pieces(PieceType::BISHOP, Color::BLACK).count();
    const int wr = (int)board.pieces(PieceType::ROOK,   Color::WHITE).count();
    const int br = (int)board.pieces(PieceType::ROOK,   Color::BLACK).count();
    const int wq = (int)board.pieces(PieceType::QUEEN,  Color::WHITE).count();
    const int bq = (int)board.pieces(PieceType::QUEEN,  Color::BLACK).count();

    // opposite-coloured bishops
    if (wb == 1 && bb == 1 && wq == 0 && bq == 0)
    {
        const int ws = board.pieces(PieceType::BISHOP, Color::WHITE).lsb();
        const int bs = board.pieces(PieceType::BISHOP, Color::BLACK).lsb();
        const bool opposite = (((ws & 7) + (ws >> 3)) & 1) != (((bs & 7) + (bs >> 3)) & 1);
        if (opposite)
        {
            if (wn + bn + wr + br == 0) return score / 2;
            if (wn + bn == 0 && wr == 1 && br == 1) return score * 3 / 4;
        }
    }

    // the side that is ahead has no pawns and only a small material edge: mostly drawn
    const int wnp = wn * SEE_VAL[1] + wb * SEE_VAL[2] + wr * SEE_VAL[3] + wq * SEE_VAL[4];
    const int bnp = bn * SEE_VAL[1] + bb * SEE_VAL[2] + br * SEE_VAL[3] + bq * SEE_VAL[4];
    if (score > 0 && wp == 0 && wnp - bnp <= SEE_VAL[2]) return score / 8;
    if (score < 0 && bp == 0 && bnp - wnp <= SEE_VAL[2]) return score / 8;
    // two knights cannot force mate against a bare king
    if (score > 0 && wp == 0 && bp == 0 && wb + wr + wq == 0 && wn == 2 && bnp == 0) return score / 16;
    if (score < 0 && bp == 0 && wp == 0 && bb + br + bq == 0 && bn == 2 && wnp == 0) return score / 16;
    return score;
}

int rook_activity_bonus(Board& board, int phase) {
    int score = 0;
    uint64_t wp = board.pieces(PieceType::PAWN, Color::WHITE).getBits();
    uint64_t bp = board.pieces(PieceType::PAWN, Color::BLACK).getBits();
    uint8_t white_pawn_files = 0, black_pawn_files = 0;
    for (int f = 0; f < 8; ++f) {
    if (wp & file_mask(f)) white_pawn_files |= (1u << f);
    if (bp & file_mask(f)) black_pawn_files |= (1u << f);
}
    int seventh_rank_bonus = (8 * phase + 12 * (24 - phase)) / 24;
    for (Color side : {Color::WHITE, Color::BLACK}) {
        uint64_t rooks = board.pieces(PieceType::ROOK, side).getBits();
                while (rooks) {
            int i = pop_lsb(rooks);
            Square sq(i);
            int  file          = (int)sq.file();
            bool friendly_pawn = (side == Color::WHITE) ? (white_pawn_files & (1u << file)) : (black_pawn_files & (1u << file));
            bool enemy_pawn    = (side == Color::WHITE) ? (black_pawn_files & (1u << file)) : (white_pawn_files & (1u << file));
            int piece_score = 0;
            if (!friendly_pawn && !enemy_pawn) piece_score += 12;
            else if (!friendly_pawn && enemy_pawn) piece_score += 7;
            int rank = (int)sq.rank();
            if ((side == Color::WHITE && rank == 6) || (side == Color::BLACK && rank == 1))
                piece_score += seventh_rank_bonus;
            score += (side == Color::WHITE) ? piece_score : -piece_score;
        }
    }
    return score;
}

int rook_behind_passed_pawn_bonus(Board& board, int phase) {
    if (phase > 8) return 0;
    int score = 0;
    uint64_t wp = board.pieces(PieceType::PAWN, Color::WHITE).getBits();
    uint64_t bp = board.pieces(PieceType::PAWN, Color::BLACK).getBits();
    uint64_t wr = board.pieces(PieceType::ROOK, Color::WHITE).getBits();
    uint64_t br = board.pieces(PieceType::ROOK, Color::BLACK).getBits();
    
    // White passers: rook behind = same file, lower rank
    uint64_t w_passers = wp;
    while (w_passers) {
        int p = pop_lsb(w_passers);
        if (is_passed_white(p, bp)) {
            int file = p & 7;
            int rank = p >> 3;
            uint64_t file_mask = FileA_Mask << file;
            uint64_t behind_mask = (1ULL << p) - 1;  // all bits below rank
            if (wr & file_mask & behind_mask) score += 22;
        }
    }
    
    // Black passers: rook behind = same file, higher rank
    uint64_t b_passers = bp;
    while (b_passers) {
        int p = pop_lsb(b_passers);
        if (is_passed_black(p, wp)) {
            int file = p & 7;
            int rank = p >> 3;
            uint64_t file_mask = FileA_Mask << file;
            uint64_t ahead_mask = ~((1ULL << (p + 1)) - 1);  // all bits above rank
            if (br & file_mask & ahead_mask) score -= 22;
        }
    }
    
    return score;
}

int endgame_king_activity_bonus(Board& board, int phase) {
    Square wk = board.kingSq(Color::WHITE);
    Square bk = board.kingSq(Color::BLACK);
    int score = 0;
    score += std::min(55, (7 - center_distance(wk)) * 10);
    score -= std::min(55, (7 - center_distance(bk)) * 10);
    int dist = manhattan(wk, bk);
    if (dist <= 3) score += (board.sideToMove() == Color::WHITE) ? 22 : -22;
    Bitboard wp = board.pieces(PieceType::PAWN, Color::WHITE);
    Bitboard bp = board.pieces(PieceType::PAWN, Color::BLACK);
    if (wp) { int d = nearest_manhattan_to_pawns(wp, wk); if (d <= 4) score += (5 - d) * 18; }
    if (bp) { int d = nearest_manhattan_to_pawns(bp, bk); if (d <= 4) score -= (5 - d) * 18; }
    return score;
}
int total_pieces(Board& board) {
    int count = 0;
    for (auto pt : {PieceType::KNIGHT, PieceType::BISHOP, PieceType::ROOK, PieceType::QUEEN}) {
        count += (int)board.pieces(pt, Color::WHITE).count();
        count += (int)board.pieces(pt, Color::BLACK).count();
    }
    return count;
}

int evaluate(Board& board, int ply) {
    (void)ply;
    // Pure static evaluation: terminal states (mate / stalemate / repetition /
    // 50-move / insufficient material) are detected by the search itself.
    // (Calling board.isGameOver() here generated every legal move per eval.)
    if (eval_state.phase <= 6) {
        // elementary endgames only exist at very low phase
        MatSig material = get_material(board);
        int eg = endgame_knowledge(board, material);
        if (eg != 0)
            return (board.sideToMove() == Color::WHITE) ? eg : -eg;
    }

    int phase = std::min(24, eval_state.phase);
    int mg_score = 0, eg_score = 0;
    mg_score += (board.sideToMove() == Color::WHITE) ? LimeTigerConfig::TEMPO_BONUS : -LimeTigerConfig::TEMPO_BONUS;
    
    uint64_t white_pawns = board.pieces(PieceType::PAWN, Color::WHITE).getBits();
    uint64_t black_pawns = board.pieces(PieceType::PAWN, Color::BLACK).getBits();
    uint64_t pawn_key    = (white_pawns * 0x9e3779b97f4a7c15ULL) ^ (black_pawns * 0xc2b2ae3d27d4eb4fULL);
    int      pawn_index  = (int)(pawn_key >> 46);   // high bits (low bits of a product are poorly mixed)
    int pawn_mg = 0, pawn_eg = 0;
    
    if (pawn_table[pawn_index].valid && pawn_table[pawn_index].key == pawn_key) {
        pawn_mg = pawn_table[pawn_index].mg_score;
        pawn_eg = pawn_table[pawn_index].eg_score;
    } else {
        auto passed = compute_passed_pawn_bonus(board);
        int ps = pawn_structure_bonus(board);
        
        // --- LOCAL FILE MASKS FOR PAWN LEVERS ---
        const uint64_t A_FILE = 0x0101010101010101ULL;
        const uint64_t H_FILE = 0x8080808080808080ULL;

        // --- PAWN LEVERS INJECTION ---
        uint64_t white_attacks = ((white_pawns & ~H_FILE) << 9) | ((white_pawns & ~A_FILE) << 7);
        uint64_t black_attacks = ((black_pawns & ~A_FILE) >> 9) | ((black_pawns & ~H_FILE) >> 7);

        int white_levers = __builtin_popcountll(white_attacks & black_pawns);
        int black_levers = __builtin_popcountll(black_attacks & white_pawns);

        int lever_mg = (white_levers - black_levers) * 24;
        int lever_eg = (white_levers - black_levers) * 6;
        // ---------------------------------------------

        auto extra = pawn_extra_bonus(white_pawns, black_pawns);
        pawn_mg = ps + passed.mg + lever_mg + extra.mg;
        pawn_eg = ps + (passed.eg * 160 / 100) + lever_eg + extra.eg;
        
        pawn_table[pawn_index].key     = pawn_key;
        pawn_table[pawn_index].mg_score = static_cast<int16_t>(pawn_mg);
        pawn_table[pawn_index].eg_score = static_cast<int16_t>(pawn_eg);
        pawn_table[pawn_index].valid    = true;
    }

    mg_score += pawn_mg; 
    eg_score += pawn_eg; 

    uint64_t wp_bits = white_pawns;
    while (wp_bits) {
        int i = pop_lsb(wp_bits);
        if (is_passed_white(i, black_pawns)) {
            int dist_enemy  = manhattan(Square(i), board.kingSq(Color::BLACK));
            int dist_friend = manhattan(Square(i), board.kingSq(Color::WHITE));
            int proximity_bonus = (7 - dist_friend) * 5;
            int proximity_penalty = (7 - dist_enemy) * 6;
            mg_score += proximity_bonus - proximity_penalty;
            eg_score += proximity_bonus - proximity_penalty;
            if (board.occ().getBits() & (1ULL << (i + 8))) { mg_score -= 50; eg_score -= 80; }
        }
    }

    uint64_t bp_bits = black_pawns;
    while (bp_bits) {
        int i = pop_lsb(bp_bits);
        if (is_passed_black(i, white_pawns)) {
            int dist_enemy  = manhattan(Square(i), board.kingSq(Color::WHITE));
            int dist_friend = manhattan(Square(i), board.kingSq(Color::BLACK));
            int proximity_bonus = (7 - dist_friend) * 5;
            int proximity_penalty = (7 - dist_enemy) * 6;
            mg_score -= (proximity_bonus - proximity_penalty);
            eg_score -= (proximity_bonus - proximity_penalty);
            if (board.occ().getBits() & (1ULL << (i - 8))) { mg_score += 50; eg_score += 80; }
        }
    }

  // --------------------------------------------------
// Material
// (currently computed once here;
// later this becomes fully incremental)
// --------------------------------------------------

mg_score += eval_state.material + eval_state.mg_pst;
eg_score += eval_state.material + eval_state.eg_pst;

    int white_bishops = eval_state.white_bishops;
    int black_bishops = eval_state.black_bishops;
    if (white_bishops >= 2) { mg_score += 35; eg_score += 55; }
    if (black_bishops >= 2) { mg_score -= 35; eg_score -= 55; }

    int white_shield = king_shield_safety(board, Color::WHITE);
    int black_shield = king_shield_safety(board, Color::BLACK);
    mg_score -= white_shield;
    mg_score += black_shield;
    eg_score -= (white_shield * 40) / 100;
    eg_score += (black_shield * 40) / 100;
    
    eg_score += endgame_king_activity_bonus(board, phase);
    mg_score += king_safety_bonus(board);
    mg_score += rook_activity_bonus(board, phase);
    eg_score += rook_behind_passed_pawn_bonus(board, phase);

    {
        auto pe = eval_pieces(board);
        mg_score += pe.mg; eg_score += pe.eg;
    }

    int blended = ((mg_score * phase) + (eg_score * (24 - phase))) / 24;
    if (phase <= 10) blended = scale_endgame(board, blended);

    return (board.sideToMove() == Color::WHITE) ? blended : -blended;
}

int game_phase(Board& board) {
    return (int)board.pieces(PieceType::KNIGHT, Color::WHITE).count() * 1 + (int)board.pieces(PieceType::KNIGHT, Color::BLACK).count() * 1
         + (int)board.pieces(PieceType::BISHOP, Color::WHITE).count() * 1 + (int)board.pieces(PieceType::BISHOP, Color::BLACK).count() * 1
         + (int)board.pieces(PieceType::ROOK,   Color::WHITE).count() * 2 + (int)board.pieces(PieceType::ROOK,   Color::BLACK).count() * 2
         + (int)board.pieces(PieceType::QUEEN,  Color::WHITE).count() * 4 + (int)board.pieces(PieceType::QUEEN,  Color::BLACK).count() * 4;
}

struct ScoredMove { Move move; int score; };

// Lazy selection sort step: bring the best remaining move to position i.
inline void pick_best(ScoredMove* sm, int i, int n) {
    int b = i;
    for (int j = i + 1; j < n; j++) if (sm[j].score > sm[b].score) b = j;
    if (b != i) std::swap(sm[i], sm[b]);
}

// Capture scores below this mark are "bad captures" (SEE < 0); the SEE value
// can be recovered as score + BAD_CAPTURE_BASE.
constexpr int BAD_CAPTURE_BASE = 5000000;

void score_moves(Board& board, Movelist& list, ScoredMove* scored, Move tt_move, int ply,
                 int (*cont1)[64], int (*cont2)[64]) {
    const int side = (board.sideToMove() == Color::WHITE) ? 1 : 0;
    for (int i = 0; i < list.size(); i++) {
        Move m = list[i]; scored[i].move = m;
        if (m == tt_move) { scored[i].score = 2000000000; continue; }

        if (board.isCapture(m)) {
            Piece attacker = board.at(m.from());
            Piece victim   = board.at(captured_square(board, m));
            int sv = see(board, m);
            int victim_type = (int)victim.type();
            scored[i].score = (sv >= 0)
                ? 10000000 + MVV_LVA[victim_type][(int)attacker.type()] * 100 + sv + capture_history[piece_idx(attacker)][m.to().index()][victim_type] / 64
                : -BAD_CAPTURE_BASE + sv;
            continue;
        }
        if (m.typeOf() == Move::PROMOTION) {
            scored[i].score = 9000000 + SEE_VAL[(int)m.promotionType()]; continue;
        }
        if (m == killer_moves[ply][0]) { scored[i].score = 800000; continue; }
        if (m == killer_moves[ply][1]) { scored[i].score = 700000; continue; }
        int hist = history[side][m.from().index()][m.to().index()];
        int sc = hist;
        if (cont1 || cont2) {
            const int pc = piece_idx(board.at(m.from()));
            const int to = m.to().index();
            if (cont1) sc += cont1[pc][to];
            if (cont2) sc += cont2[pc][to];
        }
        scored[i].score = sc;
    }
}

int quiescence(Board& board, int alpha, int beta, int ply, int qdepth) {
    report_nodes_and_check_time();
    if (stop_search) return 0;
    const bool in_check = board.inCheck();
    // (Stalemate is detected by the main search; probing for legal moves at
    //  every quiescence node was a large, needless speed cost.)
    // quiescence's own recursion must be bounded too (eval_history[ply] writes)
    if (ply >= MAX_PLY - 2) return evaluate(board, ply);
    const int orig_alpha_q = alpha;
    TTData qtte;
    const bool q_hit = tt_probe(board.hash(), qtte);
    if (q_hit && qtte.depth >= 0 && std::abs(qtte.score) < 9000) {
        if (qtte.type == EXACT) return qtte.score;
        if (qtte.type == BETA  && qtte.score >= beta)  return qtte.score;
        if (qtte.type == ALPHA && qtte.score <= alpha) return qtte.score;
    }
    int stand_pat;
    if (in_check)                                   stand_pat = -10000 + ply;
    else if (q_hit && qtte.eval != VALUE_NONE)      stand_pat = qtte.eval;
    else                                            stand_pat = evaluate(board, ply);
    int best = stand_pat;
    if (!in_check) {
        if (stand_pat >= beta) {
            if (!q_hit) tt_store(board.hash(), Move::NO_MOVE, stand_pat, 0, BETA, ply, stand_pat);
            return stand_pat;
        }
        if (stand_pat > alpha) alpha = stand_pat;
    }
    Movelist list;
    if (in_check) movegen::legalmoves(list, board);
    else {
        movegen::legalmoves<movegen::MoveGenType::CAPTURE>(list, board);
        // CAPTURE excludes quiet promotions. Generate quiet pawn moves only
        // when a penultimate-rank pawn has an empty promotion square ahead;
        // the library applies pins/king-safety rules and supplies all four choices.
        const Color us = board.sideToMove();
        const uint64_t promotion_pawns = board.pieces(PieceType::PAWN, us).getBits()
            & Bitboard(us == Color::WHITE ? Rank::RANK_7 : Rank::RANK_2).getBits();
        const uint64_t promotion_pushes = us == Color::WHITE
            ? promotion_pawns << 8 : promotion_pawns >> 8;
        if (promotion_pushes & ~board.occ().getBits()) {
            Movelist quiet_pawns;
            movegen::legalmoves<movegen::MoveGenType::QUIET>(quiet_pawns, board, PieceGenType::PAWN);
            for (Move m : quiet_pawns)
                if (m.typeOf() == Move::PROMOTION) list.add(m);
        }
    }
    if (in_check && list.size() == 0) return -10000 + ply;
    ScoredMove scored[256];
    score_moves(board, list, scored, Move::NO_MOVE, ply, nullptr, nullptr);
    for (int i = 0; i < list.size(); i++) {
        pick_best(scored, i, list.size());
        Move m = scored[i].move;
        if (!in_check) {
            // delta pruning
            if (m.typeOf() != Move::PROMOTION &&
                stand_pat + piece_value(board.at(captured_square(board, m)).type()) + 150 < alpha)
                continue;
            // losing captures (SEE < 0 is encoded in the ordering score)
            if (scored[i].score < 0) continue;
        }
        update_eval_make(board, m, eval_state, ply);
        board.makeMove(m);
        int score = -quiescence(board, -beta, -alpha, ply + 1, qdepth + 1);
        board.unmakeMove(m);
        update_eval_unmake(eval_state, ply);
        if (stop_search) return 0;
        if (score > best) {
            best = score;
            if (score >= beta) {
                tt_store(board.hash(), Move::NO_MOVE, score, 0, BETA, ply, in_check ? VALUE_NONE : stand_pat);
                return score;
            }
            if (score > alpha) alpha = score;
        }
    }
    if (std::abs(best) < 9000)
        tt_store(board.hash(), Move::NO_MOVE, best, 0, best > orig_alpha_q ? EXACT : ALPHA, ply, in_check ? VALUE_NONE : stand_pat);
    return best;
}

Move root_best_move  = Move::NO_MOVE;
int  root_best_score = 0;
bool root_updated    = false;
int  eval_stack[MAX_PLY + 4];

int pvs(Board& board,
        int alpha,
        int beta,
        int depth,
        int ply,
        bool do_null = true,
        bool verification = false,
        Move excluded = Move::NO_MOVE,
        bool cut_node = false)
{
    report_nodes_and_check_time();
    if (stop_search) return 0;
    if (game_ply >= 4095 || ply >= 254) return evaluate(board, ply);

    const bool is_root = (ply == 0);
    const bool is_pv   = (beta - alpha) > 1;

    if (!is_root && (is_repetition(board.hash(), board.halfMoveClock()) ||
                     board.halfMoveClock() >= 100 ||
                     board.isInsufficientMaterial()))
        return 0;
    if (depth <= 0) return quiescence(board, alpha, beta, ply, 0);

    // Mate Distance Pruning
    if (!is_root) {
        alpha = std::max(alpha, -10000 + ply);
        beta  = std::min(beta,  10000 - ply - 1);
        if (alpha >= beta) return alpha;
    }

    const bool in_check = board.inCheck();
    if (in_check) depth++;

    const uint64_t key = board.hash();
    TTData tte;
    const bool tt_hit = tt_probe(key, tte);
    Move tt_move = tt_hit ? tte.best_move : Move::NO_MOVE;

    // TT cutoffs only at non-PV, non-root nodes (PV lines must stay exact).
    if (tt_hit && !is_pv && !is_root && excluded == Move::NO_MOVE && tte.depth >= depth) {
        int tt_score = tte.score;
        if (tt_score > 9000)       tt_score -= ply;
        else if (tt_score < -9000) tt_score += ply;
        if (tte.type == EXACT) return tt_score;
        if (tte.type == BETA  && tt_score >= beta)  return tt_score;
        if (tte.type == ALPHA && tt_score <= alpha) return tt_score;
    }

    const int side_idx = (board.sideToMove() == Color::WHITE) ? 1 : 0;
    int static_eval = VALUE_NONE;
    if (!in_check) static_eval = (tt_hit && tte.eval != VALUE_NONE) ? tte.eval : evaluate(board, ply);
    eval_stack[ply] = static_eval;
    // Pruning eval: refine the static eval with the hash score when the bound points the right way.
    int prune_eval = static_eval;
    if (!in_check && tt_hit && std::abs(tte.score) < 9000 && excluded == Move::NO_MOVE) {
        if (tte.type == EXACT ||
            (tte.type == BETA  && tte.score > static_eval) ||
            (tte.type == ALPHA && tte.score < static_eval))
            prune_eval = tte.score;
    }
    const bool improving = !in_check && ply >= 2 &&
                           eval_stack[ply - 2] != -32000 &&
                           static_eval > eval_stack[ply - 2];

    Color us = board.sideToMove();
    const bool has_non_pawn =
        (board.pieces(PieceType::KNIGHT, us).getBits() | board.pieces(PieceType::BISHOP, us).getBits() |
         board.pieces(PieceType::ROOK, us).getBits()   | board.pieces(PieceType::QUEEN, us).getBits()) != 0;

    if (!is_pv && !in_check && !verification && std::abs(beta) < 9000) {
        // Reverse futility pruning
        if (depth <= 6) {
            int margin = 110 * depth - (improving ? 70 : 0);
            if (prune_eval - margin >= beta) return prune_eval - margin;
        }
        // Razoring
        if (depth <= 3 && prune_eval + 200 + 150 * depth <= alpha) {
            int q = quiescence(board, alpha, alpha + 1, ply, 0);
            if (q <= alpha) return q;
        }
        // Null move pruning (with verification at high depth)
        if (do_null && depth >= 3 && prune_eval >= beta && has_non_pawn) {
            int r = 3 + depth / 4 + std::min(2, (prune_eval - beta) / 200);
            move_stack[ply] = Move::NO_MOVE;
            piece_stack[ply] = -1;
            game_history[game_ply++] = key;
            board.makeNullMove();
            int null_score = -pvs(board, -beta, -beta + 1, depth - 1 - r, ply + 1, false, false, Move::NO_MOVE, !cut_node);
            board.unmakeNullMove();
            game_ply--;
            if (stop_search) return 0;
            if (null_score >= beta) {
                if (null_score > 9000) null_score = beta;   // never trust unproven mates
                if (depth >= 7) {
                    int verify_score = pvs(board, beta - 1, beta, depth - r - 1, ply, false, true, Move::NO_MOVE, cut_node);
                    if (stop_search) return 0;
                    if (verify_score >= beta) return null_score;
                } else {
                    return null_score;
                }
            }
        }
    }

    // ProbCut: if a good capture still beats beta by a margin at reduced depth, cut.
    if (USE_PROBCUT && !is_pv && !in_check && !verification && excluded == Move::NO_MOVE && depth >= 5 && std::abs(beta) < 9000) {
        const int pc_beta = beta + 200;
        const bool skip_pc = tt_hit && tte.depth >= depth - 3 && tte.type != BETA &&
                             std::abs(tte.score) < 9000 && tte.score < pc_beta;
        if (!skip_pc) {
            Movelist pcl;
            movegen::legalmoves<movegen::MoveGenType::CAPTURE>(pcl, board);
            ScoredMove psc[256];
            score_moves(board, pcl, psc, tt_move, ply, nullptr, nullptr);
            for (int i = 0; i < pcl.size(); i++) {
                pick_best(psc, i, pcl.size());
                if (psc[i].score < 0) break;                       // only non-losing captures
                const Move m = psc[i].move;
                if (see(board, m) < pc_beta - static_eval) continue;
                const int mpc = piece_idx(board.at(m.from()));
                move_stack[ply] = m; piece_stack[ply] = mpc;
                game_history[game_ply++] = key;
                update_eval_make(board, m, eval_state, ply);
                board.makeMove(m);
                int sc = -quiescence(board, -pc_beta, -pc_beta + 1, ply + 1, 0);
                if (!stop_search && sc >= pc_beta)
                    sc = -pvs(board, -pc_beta, -pc_beta + 1, depth - 4, ply + 1, true, false, Move::NO_MOVE, !cut_node);
                board.unmakeMove(m); game_ply--;
                update_eval_unmake(eval_state, ply);
                if (stop_search) return 0;
                if (sc >= pc_beta) {
                    tt_store(key, m, sc, depth - 3, BETA, ply, static_eval);
                    return sc > 9000 ? beta : sc - (pc_beta - beta);
                }
            }
        }
    }

    // Internal iterative reduction: no hash move -> this node is probably
    // not important enough to search at full depth.
    if (depth >= 4 && !in_check && tt_move == Move::NO_MOVE) depth--;

    Movelist list;
    movegen::legalmoves(list, board);
    if (list.size() == 0) return in_check ? (-10000 + ply) : 0;
    Move last_move = (ply > 0) ? move_stack[ply - 1] : Move::NO_MOVE;
    int (*cont1)[64] = nullptr;
    int (*cont2)[64] = nullptr;
    if (ply >= 1 && last_move != Move::NO_MOVE && piece_stack[ply - 1] >= 0)
        cont1 = cont_history[piece_stack[ply - 1]][last_move.to().index()];
    if (ply >= 2 && move_stack[ply - 2] != Move::NO_MOVE && piece_stack[ply - 2] >= 0)
        cont2 = cont_history[piece_stack[ply - 2]][move_stack[ply - 2].to().index()];
    ScoredMove scored[256];
    score_moves(board, list, scored, tt_move, ply, cont1, cont2);

    Move best_move = Move::NO_MOVE; int best_score = -999999;
    NodeType move_type = ALPHA; int moves_played = 0;
    Move quiet_tried[256]; int quiet_pc[256]; int quiets_tried_count = 0;
    int cap_info[32][3]; int caps_tried = 0;
    const bool singular_ok = !is_root && excluded == Move::NO_MOVE && !verification && depth >= 8 &&
                             tt_hit && tt_move != Move::NO_MOVE && tte.depth >= depth - 3 &&
                             tte.type != ALPHA && std::abs((int)tte.score) < 9000 &&
                             ply < 2 * g_root_depth;
    const int orig_alpha_unused = alpha; (void)orig_alpha_unused;

    for (int i = 0; i < list.size(); i++) {
        pick_best(scored, i, list.size());
        const Move m = scored[i].move;
        if (m == excluded) continue;
        const bool is_capture  = board.isCapture(m);
        const bool is_promo    = (m.typeOf() == Move::PROMOTION);
        const bool gives_check = static_cast<bool>(board.givesCheck(m));
        const bool quiet_move  = !is_capture && !is_promo;

        // advanced pawn pushes are treated as tactical (never pruned / reduced)
        bool pawn_push7 = false;
        if (quiet_move) {
            Piece mp = board.at(m.from());
            if (mp.type() == PieceType::PAWN) {
                int rr = (int)m.to().rank();
                if (us == Color::BLACK) rr = 7 - rr;
                pawn_push7 = (rr >= 5);
            }
        }

        if (!is_root && !in_check && !verification && best_score > -9000) {
            if (quiet_move && !gives_check && !pawn_push7 && depth <= 6) {
                // late move pruning
                int lmp_limit = (5 + depth * depth) >> (improving ? 0 : 1);
                if (quiets_tried_count >= lmp_limit) continue;
                // futility pruning
                if (prune_eval + 80 + 100 * depth <= alpha) continue;
                // history pruning: very poor quiet moves at shallow depth
                {
                    int hs0 = history[side_idx][m.from().index()][m.to().index()];
                    if (depth <= 3 && hs0 < -3000 * depth && quiets_tried_count > 0) continue;
                }
                // SEE pruning of quiet moves that walk into a clearly losing exchange
                if (m.typeOf() != Move::CASTLING && see(board, m) < -70 * depth) continue;
            }
            // prune clearly losing captures at low depth
            if (is_capture && depth <= 4 && scored[i].score < -4000000 &&
                scored[i].score + BAD_CAPTURE_BASE < -80 * depth && m != tt_move)
                continue;
        }

        // ---- singular extension (tt move only) ----
        int extension = 0;
        if (singular_ok && m == tt_move) {
            const int sing_beta  = (int)tte.score - 2 * depth;
            const int sing_depth = (depth - 1) / 2;
            const int s = pvs(board, sing_beta - 1, sing_beta, sing_depth, ply, false, false, m, cut_node);
            if (stop_search) return 0;
            if (s < sing_beta) {
                extension = 1;
                if (!is_pv && s < sing_beta - 24) extension = 2;
            }
            else if (sing_beta >= beta) return sing_beta;          // multi-cut
            else if ((int)tte.score >= beta) extension = -1;
        }

        const int mpc = piece_idx(board.at(m.from()));
        moves_played++;
        if (quiet_move) { quiet_pc[quiets_tried_count] = mpc; quiet_tried[quiets_tried_count++] = m; }
        if (is_capture && caps_tried < 32) {
            cap_info[caps_tried][0] = mpc; cap_info[caps_tried][1] = m.to().index();
            cap_info[caps_tried][2] = (int)board.at(captured_square(board, m)).type();
            caps_tried++;
        }
        move_stack[ply] = m;
        piece_stack[ply] = mpc;
        game_history[game_ply++] = key;
        update_eval_make(board, m, eval_state, ply);
        board.makeMove(m);

        const int new_depth = depth - 1 + extension;
        int score;
        int reduction = 0;
        if (moves_played == 1) {
            score = -pvs(board, -beta, -alpha, new_depth, ply + 1, true, false, Move::NO_MOVE, !cut_node && !is_pv);
        } else {
            if (!in_check && !verification && depth >= 3) {
                if (quiet_move && !gives_check && !pawn_push7 && moves_played >= (is_pv ? 5 : 4)) {
                    int r = lmr_table[std::clamp(depth, 0, 63)][std::clamp(moves_played, 0, 63)];
                    if (is_pv) r--;
                    if (!improving) r++;
                    if (USE_CUTLMR && cut_node) r++;
                    if (m == killer_moves[ply][0] || m == killer_moves[ply][1]) r--;
                    int hs = history[side_idx][m.from().index()][m.to().index()];
                    if (cont1) hs += cont1[mpc][m.to().index()];
                    if (cont2) hs += cont2[mpc][m.to().index()];
                    r -= std::clamp(hs / 8000, -2, 2);
                    reduction = std::clamp(r, 0, depth - 2);
                } else if (is_capture && !gives_check && scored[i].score < -4000000 && moves_played >= 3) {
                    reduction = 1;
                }
            }
            score = -pvs(board, -(alpha + 1), -alpha, new_depth - reduction, ply + 1, true, false, Move::NO_MOVE, true);
            if (score > alpha && reduction > 0) score = -pvs(board, -(alpha + 1), -alpha, new_depth, ply + 1, true, false, Move::NO_MOVE, !cut_node);
            if (score > alpha && score < beta)  score = -pvs(board, -beta, -alpha, new_depth, ply + 1);
        }
        board.unmakeMove(m); game_ply--;
        update_eval_unmake(eval_state, ply);
        if (stop_search) return 0;

        if (score > best_score) {
            best_score = score; best_move = m;
            if (is_root && score > alpha) { root_best_move = m; root_best_score = score; root_updated = true; }
        }
        if (score >= beta) {
            if (quiet_move) {
                if (killer_moves[ply][0] != m) { killer_moves[ply][1] = killer_moves[ply][0]; killer_moves[ply][0] = m; }
                const int bonus = std::min(1500, 150 + depth * 120);
                update_history(history[side_idx][m.from().index()][m.to().index()], bonus);
                if (cont1) update_history(cont1[mpc][m.to().index()], bonus);
                if (cont2) update_history(cont2[mpc][m.to().index()], bonus);
                // malus for every other quiet move tried here
                const int malus = std::min(1500, 150 + depth * 80);
                for (int qi = 0; qi < quiets_tried_count - 1; qi++) {
                    Move qm = quiet_tried[qi];
                    update_history(history[side_idx][qm.from().index()][qm.to().index()], -malus);
                    if (cont1) update_history(cont1[quiet_pc[qi]][qm.to().index()], -malus);
                    if (cont2) update_history(cont2[quiet_pc[qi]][qm.to().index()], -malus);
                }
            } else if (is_capture) {
                update_history(capture_history[mpc][m.to().index()][cap_info[caps_tried - 1][2]],
                               std::min(1000, 100 + depth * 80));
            }
            // malus for captures tried before the cutoff move
            for (int ci = 0; ci < caps_tried - (is_capture ? 1 : 0); ci++)
                update_history(capture_history[cap_info[ci][0]][cap_info[ci][1]][cap_info[ci][2]],
                               -std::min(1000, 100 + depth * 60));
            move_type = BETA; break;
        }
        if (score > alpha) { alpha = score; move_type = EXACT; }
    }

    if (excluded != Move::NO_MOVE && moves_played == 0) return alpha;   // only move was excluded -> singular
    if (best_move == Move::NO_MOVE && best_score == -999999) {
        // every move was pruned (should not happen); fall back to static score
        return in_check ? (-10000 + ply) : std::max(alpha, static_eval);
    }
    if (excluded == Move::NO_MOVE)
        tt_store(key, (move_type == ALPHA && !is_root) ? Move::NO_MOVE : best_move, best_score, depth, move_type, ply, static_eval);
    return best_score;
}

struct SearchLimits {
    long long soft_ms   = 2000;
    long long hard_ms   = 2000;
    int       max_depth = 64;
    uint64_t  max_nodes = 0;
    bool      infinite  = false;
};

void search(Board& board, const SearchLimits& lim) {
    start_time         = std::chrono::steady_clock::now();
    nodes              = 0;
    local_nodes        = 0;
    max_nodes_limit    = lim.max_nodes;
    current_move_limit = (int)std::min<long long>(lim.hard_ms, 2000000000LL);
    int  original_game_ply = game_ply;
    Move overall_best      = Move::NO_MOVE;
    Move prev_iter_best    = Move::NO_MOVE;
    int  stable_iters      = 0;
    int  last_stable_score = 0;
    double smoothed_score   = 0.0;
    double score_volatility = 0.0;
    bool   have_prev_score  = false;
    int    prev_score       = 0;
    const int    BASE_DELTA       = 18;
    const double VOLATILITY_GAIN  = 1.10;
    const int    MAX_INITIAL_DELTA = 120;
    const double SCORE_EMA_ALPHA   = 0.55;
    const double VOL_EMA_ALPHA      = 0.45;
    for (int p = 0; p < MAX_PLY; p++) { killer_moves[p][0] = Move::NO_MOVE; killer_moves[p][1] = Move::NO_MOVE; }
    for (int p = 0; p < MAX_PLY + 4; p++) eval_stack[p] = -32000;

    for (int depth = 1; depth <= lim.max_depth; depth++) {
        int center = (depth <= 2) ? last_stable_score
                                   : (int)std::lround(0.5 * last_stable_score + 0.5 * smoothed_score);
        int delta = std::min(MAX_INITIAL_DELTA, BASE_DELTA + (int)std::lround(VOLATILITY_GAIN * score_volatility));
        int alpha = center - delta; int beta = center + delta; int score;
        root_best_move = overall_best; root_updated = false;
        g_root_depth = depth;
        while (true) {
            score = pvs(board, alpha, beta, depth, 0);
            flush_local_nodes();
            if (stop_search) break;
            if (score <= alpha) { alpha -= delta; delta *= 2; }
            else if (score >= beta) { beta += delta; delta *= 2; }
            else break;
            if (delta > 1500) { alpha = -999999; beta = 999999; }
        }
        if (stop_search) {
            game_ply = original_game_ply;
            // an interrupted iteration still counts if it already found a new best move
            if (root_updated && root_best_move != Move::NO_MOVE) overall_best = root_best_move;
            break;
        }
        if (root_best_move != Move::NO_MOVE) overall_best = root_best_move;
        last_stable_score = score;

        {
            const int MATE_THRESHOLD_SMOOTH = 9000;
            bool current_is_mate = std::abs(last_stable_score) > MATE_THRESHOLD_SMOOTH;
            bool prev_was_mate   = have_prev_score && std::abs(prev_score) > MATE_THRESHOLD_SMOOTH;
            if (!current_is_mate) {
                if (have_prev_score && !prev_was_mate) {
                    double jump = std::abs(last_stable_score - prev_score);
                    score_volatility = VOL_EMA_ALPHA * jump + (1.0 - VOL_EMA_ALPHA) * score_volatility;
                }
                smoothed_score = have_prev_score
                    ? (SCORE_EMA_ALPHA * last_stable_score + (1.0 - SCORE_EMA_ALPHA) * smoothed_score)
                    : (double)last_stable_score;
                prev_score      = last_stable_score;
                have_prev_score = true;
            }
        }
        long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start_time).count();
        long long nps = (ms > 0) ? (nodes.load() * 1000 / ms) : 0;
        const int MATE_VALUE = 10000; const int MATE_THRESHOLD = MATE_VALUE - 100;
        std::cout << "info depth " << depth << " ";
        if (last_stable_score > MATE_THRESHOLD) {
            int mate_moves = (MATE_VALUE - last_stable_score + 1) / 2;
            std::cout << "score mate " << mate_moves << " ";
        } else if (last_stable_score < -MATE_THRESHOLD) {
            int mate_moves = -(MATE_VALUE + last_stable_score + 1) / 2;
            std::cout << "score mate " << mate_moves << " ";
        } else std::cout << "score cp " << last_stable_score << " ";
        std::cout << "nodes " << nodes.load() << " time " << ms << " nps " << nps << " pv ";
        if (overall_best != Move::NO_MOVE) {
            Board pv_board = board; Move pv_move = overall_best; int pv_depth = 0;
            while (pv_move != Move::NO_MOVE && pv_depth < depth) {
                Movelist pv_legal;
                movegen::legalmoves(pv_legal, pv_board);
                bool found = false;
                for (int i = 0; i < pv_legal.size(); i++) {
                    if (pv_legal[i] == pv_move) { found = true; break; }
                }
                if (!found) break;
                std::cout << uci::moveToUci(pv_move) << " ";
                pv_board.makeMove(pv_move); pv_depth++;
                TTData pe;
                if (tt_probe(pv_board.hash(), pe) && pe.best_move != Move::NO_MOVE) pv_move = pe.best_move;
                else pv_move = Move::NO_MOVE;
            }
        }
        std::cout << std::endl;

        // ---- time management: soft limit, scaled by best-move stability ----
        if (overall_best == prev_iter_best) stable_iters++; else stable_iters = 0;
        prev_iter_best = overall_best;
        if (!lim.infinite) {
            double scale = 1.0;
            if (stable_iters >= 4)      scale = 0.6;
            else if (stable_iters >= 2) scale = 0.8;
            else if (stable_iters == 0 && depth >= 6) scale = 1.25;
            if (ms > lim.soft_ms * scale) break;
        }
    }
    if (overall_best == Move::NO_MOVE) {
        Movelist fallback; movegen::legalmoves(fallback, board);
        if (fallback.size() > 0) overall_best = fallback[0];
    }
    // "go infinite" must not report a result before "stop"
    if (lim.infinite) while (!stop_search) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    std::cout << "bestmove " << (overall_best == Move::NO_MOVE ? "0000" : uci::moveToUci(overall_best)) << std::endl;
}

std::thread search_thread;
int g_move_overhead = 30;   // ms reserved for GUI/network latency (UCI "Move Overhead")
void wait_search() { if (search_thread.joinable()) search_thread.join(); }

void clear_search_state() {
    std::fill(transposition_table.begin(), transposition_table.end(), TTBucket());
    std::memset(history, 0, sizeof(history));
    std::memset(capture_history, 0, sizeof(capture_history));
    std::memset(cont_history, 0, sizeof(cont_history));
    for (int p = 0; p < MAX_PLY; p++) { killer_moves[p][0] = Move::NO_MOVE; killer_moves[p][1] = Move::NO_MOVE; }
}

void uci_loop() {
    Board board; std::string line;
    init_lmr_table();
    init_king_masks();
    init_pawn_masks();
    tt_resize(64);
    while (std::getline(std::cin, line)) {
        std::istringstream iss(line); std::string token; iss >> token;
        if (token == "uci") {
            std::cout << "id name Street Tiger 2.0\n";
            std::cout << "id author John R. & Coach.\n";
            std::cout << "option name Hash type spin default 64 min 1 max 4096\n";
            std::cout << "option name Move Overhead type spin default 30 min 0 max 5000\n";
            std::cout << "uciok" << std::endl;
        }
        else if (token == "isready") {
            std::cout << "readyok" << std::endl;
        }
        else if (token == "ucinewgame") {
            stop_search = true; wait_search();
            clear_search_state();
            game_ply = 0;
        }
        else if (token == "setoption") {
            std::string w, name, val; iss >> w;            // "name"
            while (iss >> w && w != "value") name += (name.empty() ? "" : " ") + w;
            iss >> val;
            if (name == "Move Overhead") g_move_overhead = std::clamp(std::atoi(val.c_str()), 0, 5000);
            if (name == "Hash") {
                stop_search = true; wait_search();
                tt_resize((size_t)std::clamp(std::atoi(val.c_str()), 1, 4096));
            }
        }
        else if (token == "position") {
            stop_search = true; wait_search();
            // Parse into temporary state: an oversized history must not leave a
            // partially updated board, repetition history, or eval state.
            Board parsed_board = board;
            constexpr std::size_t HISTORY_CAPACITY = sizeof(game_history) / sizeof(game_history[0]);
            static_assert(HISTORY_CAPACITY > MAX_PLY, "History must have search headroom");
            std::array<uint64_t, HISTORY_CAPACITY> parsed_history{};
            int parsed_ply = 0;
            bool oversized = false;
            // Reserve MAX_PLY entries for PVS, which appends to game_history.
            constexpr int MAX_POSITION_HISTORY = static_cast<int>(HISTORY_CAPACITY) - MAX_PLY;
            std::string sub; iss >> sub;
            if (sub == "startpos") { parsed_board.setFen("rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1"); iss >> sub; }
            else if (sub == "fen") { std::string fen_str; while (iss >> sub && sub != "moves") fen_str += sub + " "; parsed_board.setFen(fen_str); }
            std::string move_tok;
            while (iss >> move_tok) {
                Movelist ml; movegen::legalmoves(ml, parsed_board); Move found = Move::NO_MOVE;
                for (int i = 0; i < ml.size(); i++) { if (uci::moveToUci(ml[i]) == move_tok) { found = ml[i]; break; } }
                if (found != Move::NO_MOVE) {
                    if (parsed_ply >= MAX_POSITION_HISTORY) { oversized = true; break; }
                    parsed_history[parsed_ply++] = parsed_board.hash();
                    parsed_board.makeMove(found);
                }
            }
            if (oversized) {
                std::cout << "info string position rejected: history exceeds safe search capacity" << std::endl;
                continue;
            }
            board = parsed_board;
            std::copy_n(parsed_history.begin(), parsed_ply, game_history);
            game_ply = parsed_ply;
            eval_state = init_eval_state(board);
        } else if (token == "go") {
            stop_search = true; wait_search();
            long long wtime = -1, btime = -1, winc = 0, binc = 0, movetime = -1, movestogo = 0;
            long long depth_lim = 0, nodes_lim = 0; bool infinite = false; std::string arg;
            while (iss >> arg) {
                if      (arg == "wtime")     iss >> wtime;
                else if (arg == "btime")     iss >> btime;
                else if (arg == "winc")      iss >> winc;
                else if (arg == "binc")      iss >> binc;
                else if (arg == "movetime")  iss >> movetime;
                else if (arg == "movestogo") iss >> movestogo;
                else if (arg == "depth")     iss >> depth_lim;
                else if (arg == "nodes")     iss >> nodes_lim;
                else if (arg == "infinite")  infinite = true;
            }
            SearchLimits lim;
            const long long BIG = 1000000000LL;
            if (infinite) { lim.soft_ms = lim.hard_ms = BIG; lim.infinite = true; }
            else if (movetime > 0) { lim.soft_ms = lim.hard_ms = std::max(5LL, movetime - g_move_overhead / 2); }
            else {
                long long base = (board.sideToMove() == Color::WHITE) ? wtime : btime;
                long long inc  = (board.sideToMove() == Color::WHITE) ? winc  : binc;
                if (base >= 0) {
                    long long avail = std::max(1LL, base - g_move_overhead);
                    long long mtg   = (movestogo > 0) ? std::min(movestogo, 40LL) : 28;
                    long long soft  = avail / mtg + inc * 3 / 4;
                    soft = std::min(soft, avail * 35 / 100);
                    long long hard  = std::min(std::max(soft * 3, soft), avail * 60 / 100);
                    lim.soft_ms = std::max(5LL, soft);
                    lim.hard_ms = std::max(lim.soft_ms, hard);
                } else if (depth_lim > 0 || nodes_lim > 0) { lim.soft_ms = lim.hard_ms = BIG; }
                else { lim.soft_ms = lim.hard_ms = 2000; }
            }
            if (depth_lim > 0) lim.max_depth = (int)std::min<long long>(depth_lim, 64);
            if (nodes_lim > 0) lim.max_nodes = (uint64_t)nodes_lim;
            tt_age++;
            stop_search = false;
            Board search_board = board;
            search_thread = std::thread([search_board, lim]() mutable { search(search_board, lim); });
        } else if (token == "stop") {
            stop_search = true; wait_search();
        } else if (token == "quit") { stop_search = true; break; }
    }
    stop_search = true;
    wait_search();
}

int main() {
    uci_loop();
    return 0;
}
