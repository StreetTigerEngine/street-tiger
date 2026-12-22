// Street Tiger tuned evaluation. Every term is linear in its weight, so the
// whole function can be fitted to game results (Texel tuning, see tuner.cpp).
#ifndef ST_EVAL_HPP
#define ST_EVAL_HPP
#include "chess.hpp"
#include <cstdint>
#include <algorithm>

#define EVAL_TERMS(X) \
 X(Material,6) X(Psqt,384) \
 X(MobN,9) X(MobB,14) X(MobR,15) X(MobQ,28) \
 X(Passed,8) X(PassedDef,8) X(PassedPhalanx,8) X(PassedBlocked,8) X(PassedFree,8) X(PassedSafePush,8) \
 X(PassedOwnK,64) X(PassedEnemyK,64) \
 X(Isolated,8) X(IsolatedOpen,1) X(Doubled,8) X(Backward,8) X(BackwardOpen,1) \
 X(Phalanx,8) X(Defended,8) X(Lever,8) \
 X(BishopPair,1) X(BadBishop,9) X(OutpostN,1) X(OutpostB,1) X(ReachOutpost,1) X(MinorBehindPawn,1) \
 X(RookOpen,1) X(RookSemi,1) X(Rook7th,1) X(RookOwnPasser,1) X(RookEnemyPasser,1) X(TrappedRook,1) X(QueenRookFile,1) \
 X(ThreatByPawn,6) X(ThreatByMinor,6) X(ThreatByRook,6) X(ThreatByKing,1) X(Hanging,1) X(PawnPushThreat,1) \
 X(Shield,32) X(Storm,32) X(StormBlocked,8) X(KingOpen,1) X(KingSemi,1) X(KingPawnDist,8) \
 X(KingAtt,4) X(SafeCheck,4) X(Danger,32) X(WeakRing,9) X(NoQueenAttack,1) \
 X(Space,1) X(Tempo,1)

enum EvalTerm {
#define X(n,s) E_##n, E_##n##_end = E_##n + s - 1,
 EVAL_TERMS(X)
#undef X
 E_COUNT
};

#include "weights.hpp"   // const int EVAL_W[E_COUNT][2]

namespace steval {
using chess::Bitboard; using chess::Board; using chess::Color; using chess::PieceType; using chess::Square;
typedef uint64_t u64;

constexpr u64 FA = 0x0101010101010101ULL, FH = 0x8080808080808080ULL, LIGHT = 0x55AA55AA55AA55AAULL;
inline int pc(u64 b) { return __builtin_popcountll(b); }
inline int pop(u64& b) { int s = __builtin_ctzll(b); b &= b - 1; return s; }
inline u64 fill_up(u64 b)   { b |= b << 8; b |= b << 16; b |= b << 32; return b; }
inline u64 fill_down(u64 b) { b |= b >> 8; b |= b >> 16; b |= b >> 32; return b; }
inline u64 fwd(u64 b, int c)  { return c == 0 ? b << 8 : b >> 8; }
inline u64 front(u64 b, int c){ return c == 0 ? fill_up(b << 8) : fill_down(b >> 8); }
inline u64 patt(u64 p, int c) {
    return c == 0 ? (((p & ~FA) << 7) | ((p & ~FH) << 9)) : (((p & ~FA) >> 9) | ((p & ~FH) >> 7));
}
inline u64 adj_files(int f) { return (f > 0 ? FA << (f - 1) : 0) | (f < 7 ? FA << (f + 1) : 0); }

// packed (mg, eg) score
inline int S(int mg, int eg) { return (int)((unsigned)eg << 16) + mg; }
inline int mg_of(int s) { return (int16_t)(uint16_t)(unsigned)s; }
inline int eg_of(int s) { return (int16_t)(uint16_t)((unsigned)(s + 0x8000) >> 16); }

struct PackedW { int v[E_COUNT]; PackedW() { for (int i = 0; i < E_COUNT; i++) v[i] = S(EVAL_W[i][0], EVAL_W[i][1]); } };
inline const PackedW PW;

struct Trace { int16_t c[E_COUNT]; int phase; double eg_scale; };

struct PawnEntry { u64 wp = ~0ULL, bp = ~0ULL; int score = 0; };
inline PawnEntry pawn_cache[1 << 16];

template<bool T>
struct Evaluator {
    Trace* tr = nullptr;
    inline void add(int& s, int idx, int c, int n = 1) {
        const int k = c == 0 ? n : -n;
        s += PW.v[idx] * k;
        if constexpr (T) tr->c[idx] += k;
    }

    int pawn_structure(const u64 P[2], const u64 att[2]) {
        int s = 0;
        for (int c = 0; c < 2; ++c) {
            const u64 own = P[c], opp = P[c ^ 1];
            u64 b = own;
            while (b) {
                const int sq = pop(b), f = sq & 7, r = c == 0 ? sq >> 3 : 7 - (sq >> 3);
                const u64 bit = 1ULL << sq;
                const u64 file = FA << f;
                const bool open = !(front(bit, c) & (own | opp));
                const bool phal = own & (((bit << 1) & ~FA) | ((bit >> 1) & ~FH));
                const bool def  = att[c] & bit;
                if (phal) add(s, E_Phalanx + r, c);
                if (def)  add(s, E_Defended + r, c);
                if (opp & patt(bit, c)) add(s, E_Lever + r, c);
                if (front(bit, c) & own & file) add(s, E_Doubled + f, c);
                if (!(own & adj_files(f))) { add(s, E_Isolated + f, c); if (open) add(s, E_IsolatedOpen, c); }
                else if (!phal && !def) {
                    const u64 behind_or_level = c == 0 ? fill_down(bit) : fill_up(bit);
                    const u64 sup = ((behind_or_level << 1) & ~FA) | ((behind_or_level >> 1) & ~FH);
                    if (!(own & sup) && (att[c ^ 1] & fwd(bit, c))) { add(s, E_Backward + r, c); if (open) add(s, E_BackwardOpen, c); }
                }
            }
        }
        return s;
    }

    // white-relative packed score plus phase
    int run(const Board& board, int& phase_out) {
        const u64 occ = board.occ().getBits();
        u64 P[2], N[2], Bi[2], R[2], Q[2], all[2]; int ksq[2];
        for (int c = 0; c < 2; ++c) {
            const Color col = c == 0 ? Color::WHITE : Color::BLACK;
            P[c]  = board.pieces(PieceType::PAWN, col).getBits();
            N[c]  = board.pieces(PieceType::KNIGHT, col).getBits();
            Bi[c] = board.pieces(PieceType::BISHOP, col).getBits();
            R[c]  = board.pieces(PieceType::ROOK, col).getBits();
            Q[c]  = board.pieces(PieceType::QUEEN, col).getBits();
            all[c] = board.us(col).getBits();
            ksq[c] = board.kingSq(col).index();
        }
        const u64 pawnAtt[2] = { patt(P[0], 0), patt(P[1], 1) };
        int phase = pc(N[0] | N[1] | Bi[0] | Bi[1]) + 2 * pc(R[0] | R[1]) + 4 * pc(Q[0] | Q[1]);
        phase_out = std::min(24, phase);
        int s = 0;

        if constexpr (T) s += pawn_structure(P, pawnAtt);
        else {
            const u64 key = (P[0] * 0x9e3779b97f4a7c15ULL) ^ (P[1] * 0xc2b2ae3d27d4eb4fULL);
            PawnEntry& pe = pawn_cache[key >> 48];
            if (pe.wp != P[0] || pe.bp != P[1]) { pe.score = pawn_structure(P, pawnAtt); pe.wp = P[0]; pe.bp = P[1]; }
            s += pe.score;
        }

        // attack maps: by[c][type], all attacks and double attacks
        u64 by[2][6] = {}, any[2], two[2], ring[2];
        for (int c = 0; c < 2; ++c) {
            const u64 k = chess::attacks::king(Square(ksq[c])).getBits();
            by[c][5] = k; by[c][0] = pawnAtt[c];
            two[c] = k & pawnAtt[c]; any[c] = k | pawnAtt[c];
            ring[c] = k | (1ULL << ksq[c]); ring[c] |= fwd(ring[c], c);
        }
        int attackers[2] = {}, units[2] = {};

        for (int c = 0; c < 2; ++c) {
            const int e = c ^ 1;
            // squares not occupied by own blocked pawns / king and not hit by enemy pawns
            const u64 area = ~(pawnAtt[e] | (1ULL << ksq[c]) | (P[c] & (fwd(occ, e) | (c == 0 ? 0x0000000000FFFF00ULL : 0x00FFFF0000000000ULL))));
            const u64 span = c == 0 ? fill_down(pawnAtt[e]) : fill_up(pawnAtt[e]);
            const u64 outpost = (c == 0 ? 0x0000FFFFFF000000ULL : 0x000000FFFFFF0000ULL) & pawnAtt[c] & ~span;

            auto piece = [&](u64 bb, int type, int mobTerm, int attWeight) {
                while (bb) {
                    const int sq = pop(bb);
                    const u64 bit = 1ULL << sq;
                    const int rsq = c == 0 ? sq : sq ^ 56;
                    add(s, E_Material + type, c);
                    add(s, E_Psqt + type * 64 + rsq, c);
                    u64 a;
                    if (type == 1)      a = chess::attacks::knight(Square(sq)).getBits();
                    else if (type == 2) a = chess::attacks::bishop(Square(sq), Bitboard(occ ^ Q[c])).getBits();
                    else if (type == 3) a = chess::attacks::rook(Square(sq), Bitboard(occ ^ Q[c] ^ R[c])).getBits();
                    else                a = chess::attacks::queen(Square(sq), Bitboard(occ)).getBits();
                    two[c] |= any[c] & a; any[c] |= a; by[c][type] |= a;
                    add(s, mobTerm + pc(a & area), c);
                    if (a & ring[e]) { attackers[c]++; units[c] += attWeight + pc(a & ring[e]); add(s, E_KingAtt + type - 1, c); }

                    if (type == 1 || type == 2) {
                        if (outpost & bit) add(s, type == 1 ? E_OutpostN : E_OutpostB, c);
                        else if (type == 1 && (a & outpost & ~all[c])) add(s, E_ReachOutpost, c);
                        if (fwd(bit, c) & (P[0] | P[1])) add(s, E_MinorBehindPawn, c);
                        if (type == 2) add(s, E_BadBishop + std::min(8, pc(P[c] & ((bit & LIGHT) ? LIGHT : ~LIGHT))), c);
                    } else if (type == 3) {
                        const u64 file = FA << (sq & 7);
                        const int r = c == 0 ? sq >> 3 : 7 - (sq >> 3);
                        if (!(file & P[c])) add(s, (file & P[e]) ? E_RookSemi : E_RookOpen, c);
                        else if (pc(a & area) <= 3) {
                            const int kf = ksq[c] & 7, rf = sq & 7;
                            if ((kf < 4) == (rf < kf)) add(s, E_TrappedRook, c);
                        }
                        const int er = c == 0 ? ksq[e] >> 3 : 7 - (ksq[e] >> 3);
                        if (r == 6 && (er == 7 || (P[e] & (0xFFULL << (sq & 56))))) add(s, E_Rook7th, c);
                        if (file & Q[e]) add(s, E_QueenRookFile, c);
                    }
                }
            };
            piece(N[c], 1, E_MobN, 2);
            piece(Bi[c], 2, E_MobB, 2);
            piece(R[c], 3, E_MobR, 3);
            piece(Q[c], 4, E_MobQ, 5);

            u64 b = P[c];
            while (b) { const int sq = pop(b), rsq = c == 0 ? sq : sq ^ 56; add(s, E_Material, c); add(s, E_Psqt + rsq, c); }
            add(s, E_Psqt + 5 * 64 + (c == 0 ? ksq[c] : ksq[c] ^ 56), c);
            if (pc(Bi[c] & LIGHT) && pc(Bi[c] & ~LIGHT)) add(s, E_BishopPair, c);
        }

        for (int c = 0; c < 2; ++c) {
            const int e = c ^ 1;
            const u64 kbit = 1ULL << ksq[e];

            // ---- passed pawns ----
            u64 b = P[c];
            while (b) {
                const int sq = pop(b);
                const u64 bit = 1ULL << sq, path = front(bit, c);
                if (path & P[c]) continue;
                const u64 span = path | ((path << 1) & ~FA) | ((path >> 1) & ~FH);
                if (span & P[e]) continue;
                const int r = c == 0 ? sq >> 3 : 7 - (sq >> 3);
                const int stop = c == 0 ? sq + 8 : sq - 8;
                const u64 stopbit = 1ULL << stop;
                add(s, E_Passed + r, c);
                if (pawnAtt[c] & bit) add(s, E_PassedDef + r, c);
                if (P[c] & (((bit << 1) & ~FA) | ((bit >> 1) & ~FH))) add(s, E_PassedPhalanx + r, c);
                if (occ & stopbit) add(s, E_PassedBlocked + r, c);
                else {
                    if (!(path & (all[e] | any[e]))) add(s, E_PassedFree + r, c);
                    else if (!(any[e] & stopbit)) add(s, E_PassedSafePush + r, c);
                }
                auto dist = [&](int k) { return std::max(std::abs((k & 7) - (stop & 7)), std::abs((k >> 3) - (stop >> 3))); };
                add(s, E_PassedOwnK + r * 8 + dist(ksq[c]), c);
                add(s, E_PassedEnemyK + r * 8 + dist(ksq[e]), c);
                const u64 behind = c == 0 ? fill_down(bit >> 8) : fill_up(bit << 8);
                if (behind & R[c]) add(s, E_RookOwnPasser, c);
                if (behind & R[e]) add(s, E_RookEnemyPasser, c);
            }

            // ---- threats ----
            const u64 their[6] = { P[e], N[e], Bi[e], R[e], Q[e], 0 };
            const u64 strong = pawnAtt[e] | (two[e] & ~two[c]);
            const u64 weak = all[e] & any[c] & ~strong;
            for (int t = 1; t < 5; ++t) if (pawnAtt[c] & their[t]) add(s, E_ThreatByPawn + t, c, pc(pawnAtt[c] & their[t]));
            for (int t = 0; t < 5; ++t) {
                const u64 m = (by[c][1] | by[c][2]) & their[t] & (t >= 3 ? ~0ULL : ~strong);
                if (m) add(s, E_ThreatByMinor + t, c, pc(m));
                const u64 r = by[c][3] & their[t] & (t == 4 ? ~0ULL : ~strong);
                if (r) add(s, E_ThreatByRook + t, c, pc(r));
            }
            if (weak & by[c][5]) add(s, E_ThreatByKing, c);
            const u64 hang = weak & ~P[e] & (~any[e] | two[c]);
            if (hang) add(s, E_Hanging, c, pc(hang));
            u64 push = fwd(P[c], c) & ~occ;
            push |= fwd(push & (c == 0 ? 0xFFULL << 16 : 0xFFULL << 40), c) & ~occ;
            push &= ~pawnAtt[e] & (any[c] | ~any[e]);
            const int pt = pc(patt(push, c) & all[e] & ~P[e]);
            if (pt) add(s, E_PawnPushThreat, c, pt);

            // ---- space ----
            {
                const u64 region = (c == 0 ? 0x000000003C3C3C00ULL : 0x003C3C3C00000000ULL);
                const int n = pc(region & ~P[c] & ~pawnAtt[e]);
                const int pieces = pc(all[c] & ~P[c]);
                if (phase_out >= 12) add(s, E_Space, c, n * pieces / 8);
            }

            // ---- king safety of side c ----
            const int kf = ksq[c] & 7, kr = ksq[c] >> 3;
            const int centre = std::clamp(kf, 1, 6);
            const u64 ahead = c == 0 ? (~0ULL << (8 * kr)) : (~0ULL >> (8 * (7 - kr)));
            for (int f = centre - 1; f <= centre + 1; ++f) {
                const u64 ff = FA << f;
                const u64 mine = P[c] & ff & ahead, theirs = P[e] & ff & ahead;
                const int edge = std::min(f, 7 - f);
                int mr = 0, tr_ = 0;   // relative rank of closest pawn, 0 = none
                if (mine)   { const int sq = c == 0 ? __builtin_ctzll(mine) : 63 - __builtin_clzll(mine);     mr  = c == 0 ? sq >> 3 : 7 - (sq >> 3); }
                if (theirs) { const int sq = c == 0 ? __builtin_ctzll(theirs) : 63 - __builtin_clzll(theirs); tr_ = c == 0 ? sq >> 3 : 7 - (sq >> 3); }
                add(s, E_Shield + edge * 8 + mr, c);
                if (mr && tr_ == mr + 1) add(s, E_StormBlocked + tr_, c);
                else add(s, E_Storm + edge * 8 + tr_, c);
            }
            if (!(P[c] & (FA << kf))) add(s, (P[e] & (FA << kf)) ? E_KingSemi : E_KingOpen, c);
            if (P[c] | P[e]) {
                u64 pp = P[c] | P[e]; int d = 7;
                while (pp) { const int sq = pop(pp); d = std::min(d, std::max(std::abs((sq & 7) - kf), std::abs((sq >> 3) - kr))); }
                add(s, E_KingPawnDist + d, c);
            }

            // ---- attack by c against the enemy king ----
            const u64 safe = ~all[c] & (~any[e] | (two[c] & ~two[e] & (by[e][5] | by[e][4])));
            const int ek = ksq[e];
            const u64 dg = chess::attacks::bishop(Square(ek), Bitboard(occ)).getBits();
            const u64 og = chess::attacks::rook(Square(ek), Bitboard(occ)).getBits();
            const u64 nc = chess::attacks::knight(Square(ek)).getBits();
            int checks = 0;
            if (nc & by[c][1] & safe)        { add(s, E_SafeCheck + 0, c); checks += 3; }
            if (dg & by[c][2] & safe)        { add(s, E_SafeCheck + 1, c); checks += 2; }
            if (og & by[c][3] & safe)        { add(s, E_SafeCheck + 2, c); checks += 4; }
            if ((dg | og) & by[c][4] & safe) { add(s, E_SafeCheck + 3, c); checks += 4; }
            if (attackers[c] >= 2 || (attackers[c] == 1 && Q[c])) {
                const u64 wk = ring[e] & any[c] & ~two[e] & (~any[e] | by[e][5] | by[e][4]);
                add(s, E_Danger + std::min(31, units[c] + checks), c);
                add(s, E_WeakRing + std::min(8, pc(wk)), c);
                if (!Q[c]) add(s, E_NoQueenAttack, c);
            }
            (void)kbit;
        }
        add(s, E_Tempo, board.sideToMove() == Color::WHITE ? 0 : 1);
        return s;
    }
};

// Multiplier for the endgame score in drawish material. 'eg' is white-relative.
inline double eg_scale(const Board& board, int eg) {
    const Color strong = eg > 0 ? Color::WHITE : Color::BLACK;
    const Color weak = eg > 0 ? Color::BLACK : Color::WHITE;
    auto cnt = [&](PieceType t, Color c) { return pc(board.pieces(t, c).getBits()); };
    auto npm = [&](Color c) { return 3 * cnt(PieceType::KNIGHT, c) + 3 * cnt(PieceType::BISHOP, c) + 5 * cnt(PieceType::ROOK, c) + 9 * cnt(PieceType::QUEEN, c); };
    const int sp = cnt(PieceType::PAWN, strong), sn = npm(strong), wn = npm(weak);
    if (sp == 0 && sn - wn <= 3) return sn < 5 ? 0.0 : 0.125;
    if (sp == 0 && sn == 6 && cnt(PieceType::KNIGHT, strong) == 2 && wn == 0) return 0.0625;
    const u64 wb = board.pieces(PieceType::BISHOP, Color::WHITE).getBits(), bb = board.pieces(PieceType::BISHOP, Color::BLACK).getBits();
    if (pc(wb) == 1 && pc(bb) == 1 && ((wb & LIGHT) != 0) != ((bb & LIGHT) != 0)) {
        if (sn == 3 && wn == 3) return std::min(1.0, 0.30 + 0.12 * sp);
        return 0.85;
    }
    return std::min(1.0, 0.70 + 0.08 * sp);
}

inline int eval_white(const Board& board) {
    Evaluator<false> ev; int phase;
    const int s = ev.run(board, phase);
    const int mg = mg_of(s), eg = eg_of(s);
    return (mg * phase + int(eg * eg_scale(board, eg)) * (24 - phase)) / 24;
}
} // namespace steval
#endif
