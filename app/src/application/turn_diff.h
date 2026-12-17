/* Bounded, line-oriented Myers comparison. No repository or host process.
 * Rows borrow input bytes for the duration of Emit only. */
#ifndef MDO_TURN_DIFF_H
#define MDO_TURN_DIFF_H

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#define TURN_DIFF_LINES 120000
#define TURN_DIFF_DISTANCE 1024

typedef struct TurnLine {
    const char* Data;
    size_t Size;
    uint32_t Hash;
} TurnLine;

typedef struct TurnEdit {
    char Kind;
    int Old, New;
} TurnEdit;

typedef struct TurnPatch {
    int Added, Removed;
    void (*Emit)(void*, char, const char*, size_t);
    void* User;
} TurnPatch;

/* Include the terminator in the key so a changed final newline is visible. */
static TurnLine* TurnLines(const char* Text, size_t Bytes, int* Count)
{
    int N = 0;
    for (size_t i = 0; i < Bytes; ++i)
        if (Text[i] == '\n' || i + 1 == Bytes) {
            if (++N > TURN_DIFF_LINES) return NULL;
        }
    TurnLine* Lines = calloc((size_t)N + 1, sizeof(*Lines));
    if (!Lines) return NULL;
    int At = 0;
    size_t Start = 0;
    uint32_t Hash = 2166136261u;
    for (size_t i = 0; i < Bytes; ++i) {
        Hash = (Hash ^ (unsigned char)Text[i]) * 16777619u;
        if (Text[i] == '\n' || i + 1 == Bytes) {
            Lines[At].Data = Text + Start;
            Lines[At].Size = i + 1 - Start;
            Lines[At++].Hash = Hash;
            Start = i + 1;
            Hash = 2166136261u;
        }
    }
    *Count = N;
    return Lines;
}

static bool TurnSameLine(const TurnLine* A, const TurnLine* B)
{
    return A->Hash == B->Hash && A->Size == B->Size &&
        !memcmp(A->Data, B->Data, A->Size);
}

/* Each row of the trace contains D+1 reachable diagonals. Reconstruct
 * backwards into the suffix of Ops, then move it into place. */
static int TurnShortest(const TurnLine* A, int N, const TurnLine* B, int M, char* Ops)
{
    if (!N || !M) {
        memset(Ops, N ? '-' : '+', (size_t)(N + M));
        return N + M;
    }
    int Bound = N + M < TURN_DIFF_DISTANCE ? N + M : TURN_DIFF_DISTANCE;
    if (abs(N - M) > Bound) return -1;
    int* Trace = malloc((size_t)(Bound + 1) * (Bound + 2) / 2 * sizeof(int));
    if (!Trace) return -1;
    int End = N + M, At = End;
    for (int D = 0; D <= Bound; ++D) {
        int* Row = Trace + D * (D + 1) / 2;
        int* Prev = Row - D;
        for (int I = 0; I <= D; ++I) {
            int X = !D ? 0 : (!I || (I < D && Prev[I-1] < Prev[I])) ? Prev[I] : Prev[I-1] + 1;
            int Y = X - (2 * I - D);
            while (X < N && Y < M && TurnSameLine(A + X, B + Y)) { ++X; ++Y; }
            Row[I] = X;
            if (X != N || Y != M) continue;
            for (int K = D; K; --K) {
                int* P = Trace + (K - 1) * K / 2;
                int J = (X - Y + K) / 2;
                bool Insert = !J || (J < K && P[J-1] < P[J]);
                int Last = Insert ? P[J] : P[J-1] + 1;
                while (X > Last) { Ops[--At] = ' '; --X; --Y; }
                Ops[--At] = Insert ? '+' : '-';
                if (Insert) --Y; else --X;
            }
            while (X-- > 0) Ops[--At] = ' ';
            memmove(Ops, Ops + At, (size_t)(End - At));
            free(Trace);
            return End - At;
        }
    }
    free(Trace);
    return -1;
}

/* Three context lines on each side, merging touching hunks. */
static void TurnHunks(TurnPatch* P, const TurnEdit* Ops, int Count,
    const TurnLine* A, const TurnLine* B)
{
    for (int I = 0; I < Count;) {
        if (Ops[I].Kind == ' ') { ++I; continue; }
        int From = I > 3 ? I - 3 : 0, Last = I;
        for (++I; I < Count && I <= Last + 7; ++I)
            if (Ops[I].Kind != ' ') Last = I;
        int To = Last + 4 < Count ? Last + 4 : Count;
        int N = Ops[To].Old - Ops[From].Old, M = Ops[To].New - Ops[From].New;
        char Header[96];
        int Len = snprintf(Header, sizeof(Header), "@@ -%d,%d +%d,%d @@",
            Ops[From].Old + !!N, N, Ops[From].New + !!M, M);
        P->Emit(P->User, '@', Header, (size_t)Len);
        for (int J = From; J < To; ++J) {
            char Kind = Ops[J].Kind;
            const TurnLine* Line = Kind == '+' ? B + Ops[J].New : A + Ops[J].Old;
            bool Eol = Line->Data[Line->Size-1] == '\n';
            P->Emit(P->User, Kind, Line->Data, Line->Size - Eol);
            if (!Eol) P->Emit(P->User, '\\', " No newline at end of file", 26);
        }
    }
}

/* Refuse excessive work without inventing line counts. */
static bool TurnCompare(TurnPatch* P, const char* Old, size_t OldBytes,
    const char* New, size_t NewBytes)
{
    int N = 0, M = 0, Start = 0, Tail = 0;
    TurnLine* A = TurnLines(Old, OldBytes, &N);
    TurnLine* B = TurnLines(New, NewBytes, &M);
    char* Ops = malloc((size_t)N + M + 1);
    TurnEdit* Edits = NULL;
    bool Ok = false;
    P->Added = P->Removed = 0;
    if (!A || !B || !Ops) goto done;
    while (Start < N && Start < M && TurnSameLine(A + Start, B + Start)) ++Start;
    while (Tail < N - Start && Tail < M - Start &&
        TurnSameLine(A + N - Tail - 1, B + M - Tail - 1)) ++Tail;
    int Mid = TurnShortest(A + Start, N - Start - Tail, B + Start, M - Start - Tail, Ops + Start);
    if (Mid < 0) goto done;
    memset(Ops, ' ', (size_t)Start);
    memset(Ops + Start + Mid, ' ', (size_t)Tail);
    int Count = Start + Mid + Tail;
    if (P->Emit) {
        Edits = calloc((size_t)Count + 1, sizeof(*Edits));
        if (!Edits) goto done;
    }
    for (int I = 0; I < Count; ++I) {
        P->Added += Ops[I] == '+';
        P->Removed += Ops[I] == '-';
        if (Edits) {
            Edits[I].Kind = Ops[I];
            Edits[I+1].Old = Edits[I].Old + (Ops[I] != '+');
            Edits[I+1].New = Edits[I].New + (Ops[I] != '-');
        }
    }
    if (Edits) TurnHunks(P, Edits, Count, A, B);
    Ok = true;
done:
    free(Edits); free(Ops); free(A); free(B);
    return Ok;
}
#endif
