// ============================================================================
// STREET TIGER 3.0
// Independent C++17 UCI Chess Engine
// Developers: John R. & Coach.
// December 2026
//
// Classical evaluation | Single-threaded search | No NNUE
// Derived directly from Street Tiger 2.1 (tested competitive reference).
//
// EVALUATION -- Major redesign introduced in 2.1
// - Texel-tuned classical evaluation: 858 middlegame/endgame weight pairs
//   (1,716 scalar weights), fitted to 725,000 labelled positions (developer data).
// - Tapered material and piece-square evaluation, safe mobility, pawn structure,
//   passed-pawn activity, threats, outposts, bishop pair and rook activity.
// - King safety, pawn shields and storms, safe checks and king-zone pressure.
// - Material-based phase calculation, pawn cache, endgame scaling and
//   specialized elementary mating-endgame evaluation.
// - Frozen eval.hpp and weights.hpp; no external network or runtime tuner.
//
// SEARCH -- Improvements introduced in 2.1
// - Pawn and non-pawn correction history; raw static evaluation cached in TT.
// - Quiescence hash moves and quiet promotions (including underpromotions).
// - Refined pruning and adaptive late-move reduction re-search depths.
// - Adaptive aspiration windows and best-move-stability time management.
//
// INHERITED SEARCH FOUNDATION
// - Iterative deepening, principal variation search, singular extensions,
//   null-move pruning with verification, SEE and history-based move ordering.
// - 16-byte TT entries, four-entry buckets, lazy move selection, capture and
//   continuation history, cut-node LMR, optional ProbCut (disabled by default).
//
// DEVELOPMENT BENCHMARK -- Street Tiger 2.1, December 2026
// - 100 games vs Street Tiger 2.0 at 2+1: 89 wins, 11 draws, 0 losses (94.5%).
//   Direct relative performance gain: approximately +494 Elo.
// - 400 external games at 2+1: 108 wins, 222 draws, 70 losses (54.75%).
//   Estimated performance: approximately 3189 Elo (~3200), using supplied
//   opponent reference ratings; unofficial, not an independent rating.
// - Six extended games at 15+1: five wins, one loss.
// - Total development benchmark: 506 games.
//
// BUILD: street_tiger_3_0.cpp, chess.hpp, eval.hpp, weights.hpp.
// tuner.cpp is development-only; pst.hpp is no longer required.
// Disservin chess-library (MIT); see chess.hpp for its original licence.
//
// Old school engine that plays fun chess.
// ============================================================================

#include "chess.hpp"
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
#define ENGINE_NAME "Street Tiger 3.0"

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

// Correction history: learns how far the static eval is from search results for
// a given pawn structure / piece placement and nudges it accordingly.
constexpr int CORR_SIZE = 1 << 14;
int corr_pawn[2][CORR_SIZE]    = {};
int corr_np[2][2][CORR_SIZE]   = {};
uint64_t root_best_nodes = 0;      // nodes spent below the current best root move
inline int piece_idx(Piece p) { return (int)p.type() * 2 + (int)p.color(); }
int  lmr_table[65][65]               = {};

uint64_t game_history[4096]; 
int      game_ply = 0;
Move     move_stack[MAX_PLY];
int      piece_stack[MAX_PLY];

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

#include "eval.hpp"

int evaluate(Board& board, int ply) {
    (void)ply;
    const bool white = board.sideToMove() == Color::WHITE;
    const int npc = (board.occ() ^ board.pieces(PieceType::PAWN)).count() - 2;
    if (npc <= 2) {   // elementary mating endgames
        const int eg = endgame_knowledge(board, get_material(board));
        if (eg != 0) return white ? eg : -eg;
    }
    const int v = steval::eval_white(board);
    return white ? v : -v;
}

struct ScoredMove { Move move; int score; };

struct CorrIdx { int p, w, b; };
inline CorrIdx corr_index(Board& board) {
    auto mix = [](uint64_t a, uint64_t b) { return (int)(((a * 0x9e3779b97f4a7c15ULL) ^ (b * 0xc2b2ae3d27d4eb4fULL)) >> 50); };
    auto np = [&](Color c) {
        return mix(board.pieces(PieceType::KNIGHT, c).getBits() | (board.pieces(PieceType::ROOK, c).getBits() << 1) | board.pieces(PieceType::KING, c).getBits(),
                   board.pieces(PieceType::BISHOP, c).getBits() | (board.pieces(PieceType::QUEEN, c).getBits() << 1));
    };
    return { mix(board.pieces(PieceType::PAWN, Color::WHITE).getBits(), board.pieces(PieceType::PAWN, Color::BLACK).getBits()),
             np(Color::WHITE), np(Color::BLACK) };
}
inline int correct_eval(Board& board, int raw) {
    const int s = board.sideToMove() == Color::WHITE ? 0 : 1;
    const CorrIdx i = corr_index(board);
    const int c = (2 * corr_pawn[s][i.p] + corr_np[0][s][i.w] + corr_np[1][s][i.b]) / 1024;
    // fade towards zero as the fifty-move counter rises
    const int v = raw * (200 - std::min<int>(100, board.halfMoveClock())) / 200;
    return std::clamp(v + c, -8900, 8900);
}
inline void update_correction(Board& board, int diff, int depth) {
    const int s = board.sideToMove() == Color::WHITE ? 0 : 1;
    const CorrIdx i = corr_index(board);
    const int w = std::min(depth + 1, 16);
    auto upd = [&](int& v) { v = std::clamp((v * (256 - w) + std::clamp(diff, -256, 256) * 256 * w) / 256, -64 * 256, 64 * 256); };
    upd(corr_pawn[s][i.p]); upd(corr_np[0][s][i.w]); upd(corr_np[1][s][i.b]);
}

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
    int stand_pat = -10000 + ply, raw_eval = VALUE_NONE;
    if (!in_check) {
        raw_eval  = (q_hit && qtte.eval != VALUE_NONE) ? qtte.eval : evaluate(board, ply);
        stand_pat = correct_eval(board, raw_eval);
    }
    Move q_best = Move::NO_MOVE;
    int best = stand_pat;
    if (!in_check) {
        if (stand_pat >= beta) {
            if (!q_hit) tt_store(board.hash(), Move::NO_MOVE, stand_pat, 0, BETA, ply, raw_eval);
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
    score_moves(board, list, scored, q_hit ? qtte.best_move : Move(Move::NO_MOVE), ply, nullptr, nullptr);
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
        board.makeMove(m);
        int score = -quiescence(board, -beta, -alpha, ply + 1, qdepth + 1);
        board.unmakeMove(m);
        if (stop_search) return 0;
        if (score > best) {
            best = score;
            if (score > alpha) q_best = m;
            if (score >= beta) {
                tt_store(board.hash(), m, score, 0, BETA, ply, raw_eval);
                return score;
            }
            if (score > alpha) alpha = score;
        }
    }
    if (std::abs(best) < 9000)
        tt_store(board.hash(), q_best, best, 0, best > orig_alpha_q ? EXACT : ALPHA, ply, raw_eval);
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
    int static_eval = VALUE_NONE, raw_eval = VALUE_NONE;
    if (!in_check) {
        raw_eval    = (tt_hit && tte.eval != VALUE_NONE) ? tte.eval : evaluate(board, ply);
        static_eval = correct_eval(board, raw_eval);
    }
    if (ply + 1 < MAX_PLY) { killer_moves[ply + 1][0] = Move::NO_MOVE; killer_moves[ply + 1][1] = Move::NO_MOVE; }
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
            if (prune_eval - margin >= beta) return (prune_eval + beta) / 2;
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
                board.makeMove(m);
                int sc = -quiescence(board, -pc_beta, -pc_beta + 1, ply + 1, 0);
                if (!stop_search && sc >= pc_beta)
                    sc = -pvs(board, -pc_beta, -pc_beta + 1, depth - 4, ply + 1, true, false, Move::NO_MOVE, !cut_node);
                board.unmakeMove(m); game_ply--;
                if (stop_search) return 0;
                if (sc >= pc_beta) {
                    tt_store(key, m, sc, depth - 3, BETA, ply, raw_eval);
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

    bool board_tt_capture = false;
    for (int i = 0; i < list.size(); i++) if (list[i] == tt_move) { board_tt_capture = board.isCapture(tt_move); break; }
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
            if (is_capture && depth <= 6 && scored[i].score < -4000000 &&
                scored[i].score + BAD_CAPTURE_BASE < -90 * depth && m != tt_move)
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
        board.makeMove(m);

        int new_depth = depth - 1 + extension;
        const uint64_t nodes_before = is_root ? nodes.load(std::memory_order_relaxed) + local_nodes : 0;
        int score;
        int reduction = 0;
        if (moves_played == 1) {
            score = -pvs(board, -beta, -alpha, new_depth, ply + 1, true, false, Move::NO_MOVE, !cut_node && !is_pv);
        } else {
            if (!in_check && !verification && depth >= 3) {
                if (quiet_move && !gives_check && !pawn_push7 && moves_played >= (is_pv ? 5 : 4)) {
                    int r = lmr_table[std::clamp(depth, 0, 63)][std::clamp(moves_played, 0, 63)];
                    if (is_pv) r--;
                    if (tt_move != Move::NO_MOVE && board_tt_capture) r++;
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
            if (score > alpha && reduction > 0) {
                // a very strong reduced result earns one extra ply, a marginal one loses it
                if (!is_root && score > best_score + 70 && ply < 2 * g_root_depth) new_depth++;
                else if (score < best_score + new_depth && new_depth > reduction) new_depth--;
                score = -pvs(board, -(alpha + 1), -alpha, new_depth, ply + 1, true, false, Move::NO_MOVE, !cut_node);
            }
            if (score > alpha && score < beta)  score = -pvs(board, -beta, -alpha, new_depth, ply + 1);
        }
        board.unmakeMove(m); game_ply--;
        if (stop_search) return 0;

        if (score > best_score) {
            best_score = score; best_move = m;
            if (is_root && score > alpha) {
                root_best_move = m; root_best_score = score; root_updated = true;
                root_best_nodes = nodes.load(std::memory_order_relaxed) + local_nodes - nodes_before;
            }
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
        {
        if (!in_check && std::abs(best_score) < 9000 &&
            (best_move == Move::NO_MOVE || move_type == ALPHA || !board.isCapture(best_move)) &&
            !(move_type == BETA && best_score <= static_eval) && !(move_type == ALPHA && best_score >= static_eval))
            update_correction(board, best_score - static_eval, depth);
        tt_store(key, (move_type == ALPHA && !is_root) ? Move::NO_MOVE : best_move, best_score, depth, move_type, ply, raw_eval);
    }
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
        const uint64_t iter_start_nodes = nodes.load();
        const int iter_prev_score = last_stable_score;
        root_best_nodes = 0;
        while (true) {
            score = pvs(board, alpha, beta, depth, 0);
            flush_local_nodes();
            if (stop_search) break;
            if (score <= alpha) { beta = (alpha + beta) / 2; alpha -= delta; delta *= 2; }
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
            if (depth >= 7) {
                // spend less when the best move is stable and already takes most of the effort
                const double frac = std::min(1.0, (double)root_best_nodes / std::max<uint64_t>(1, nodes.load() - iter_start_nodes));
                const double stab = 1.3 - 0.1 * std::min(stable_iters, 6);
                const double drop = std::clamp(1.0 + (iter_prev_score - score) / 100.0, 0.85, 1.45);
                scale = std::clamp((1.55 - frac) * 1.4, 0.5, 1.6) * stab * drop;
            }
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
    std::memset(corr_pawn, 0, sizeof(corr_pawn));
    std::memset(corr_np, 0, sizeof(corr_np));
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
            std::cout << "id name Street Tiger 3.0\n";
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
