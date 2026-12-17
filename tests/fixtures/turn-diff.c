#include "../../app/src/application/turn_diff.h"
#include <assert.h>

static int Headers, Notices;
static void Row(void* User, char Kind, const char* Text, size_t Size)
{
    (void)User;
    if (Kind == '@') {
        assert(Size > 10 && !strncmp(Text, "@@ -", 4));
        ++Headers;
    }
    if (Kind == '\\') { assert(Size == strlen(Text)); ++Notices; }
}

/* Cross-check edit distance against a small independent LCS implementation. */
int main(void)
{
    TurnPatch P = {0, 0, Row, NULL};
    for (int T = 0; T < 10000; ++T) {
        int L[25][25] = {{0}}, N = rand()%24, M = rand()%24;
        char A[50], B[50];
        for (int I=0; I<N; ++I) { A[I*2]='a'+rand()%5; A[I*2+1]='\n'; }
        for (int J=0; J<M; ++J) { B[J*2]='a'+rand()%5; B[J*2+1]='\n'; }
        for (int I=1; I<=N; ++I) for (int J=1; J<=M; ++J)
            L[I][J] = A[2*I-2] == B[2*J-2] ? 1 + L[I-1][J-1] :
                L[I-1][J] > L[I][J-1] ? L[I-1][J] : L[I][J-1];
        assert(TurnCompare(&P,A,2*N,B,2*M));
        assert(P.Added == M-L[N][M] && P.Removed == N-L[N][M]);
    }
    Headers=0;
    char A[]="a\n1\n2\n3\n4\n5\n6\n7\nb\n", B[]="A\n1\n2\n3\n4\n5\n6\n7\nB";
    assert(TurnCompare(&P,A,strlen(A),B,strlen(B)) && Headers==2 && Notices==1);
    assert(TurnCompare(&P,"a\r\n",3,"a\n",2) && P.Added==1 && P.Removed==1);
    assert(TurnCompare(&P,"",0,"",0) && !P.Added && !P.Removed);
    char Big[4096]; memset(Big,'\n',sizeof(Big));
    assert(!TurnCompare(&P,"x",1,Big,sizeof(Big)));
    assert(TurnCompare(&P,"",0,Big,sizeof(Big)) && P.Added == 4096);
    puts("PASS bounded Myers, 10000 LCS comparisons, hunks and newline boundaries");
}
