#ifndef XWORK_TEXT_INC_H
#define XWORK_TEXT_INC_H

/* Shared by file pages, process previews and grep. Never transcode the
 * retained file. Cursors and scan budgets always refer to source bytes. */
typedef struct {
    xencoding Unicode;
    unsigned Page;
    size_t Bom;
    const char *Name;
} xwork_text_codec;

static bool xwork__codec_name(const char *Name, xwork_text_codec *C)
{
    static const struct { const char *Name; xencoding Unicode; } Known[] = {
        {"utf-8",XENCODING_UTF8}, {"utf-16le",XENCODING_UTF16_LE},
        {"utf-16be",XENCODING_UTF16_BE}, {"utf-32le",XENCODING_UTF32_LE},
        {"utf-32be",XENCODING_UTF32_BE}
    };
    memset(C,0,sizeof(*C));
    if (!Name || !strcmp(Name,"auto")) return true;
    for (size_t i=0;i<sizeof(Known)/sizeof(*Known);i++)
        if (!strcmp(Name,Known[i].Name)) {
            C->Name=Known[i].Name;
            C->Unicode=Known[i].Unicode;
            return true;
        }
#ifdef _WIN32
    if (!strcmp(Name,"oem")) { C->Page=GetOEMCP(); C->Name="oem"; }
    else if (!strcmp(Name,"ansi")) { C->Page=GetACP(); C->Name="ansi"; }
    else if (!strcmp(Name,"gbk") || !strcmp(Name,"cp936")) { C->Page=936; C->Name="gbk"; }
    else return false;
    if (C->Page==CP_UTF8) return xwork__codec_name("utf-8",C);
    return IsValidCodePage(C->Page)!=0;
#else
    return false;
#endif
}

static size_t xwork__utf8_prefix(const unsigned char *P,size_t N)
{
    if (!N) return 0;
    size_t I=N-1;
    while (I && N-I<4 && (P[I]&0xc0)==0x80) I--;
    unsigned char B=P[I];
    if ((B>=0xc2 && B<=0xdf && N-I<2) || (B>=0xe0 && B<=0xef && N-I<3) ||
        (B>=0xf0 && B<=0xf4 && N-I<4)) return I;
    return N;
}

static bool xwork__codec_probe(xwork_text_codec *C,const char *Name,const unsigned char *P,
                                size_t N,bool More,bool Process)
{
    if (!xwork__codec_name(Name,C)) return false;
    xencodingguess G=xrtEncodingGuess((xbytesview){P,N});
    if (C->Name) {
        if (G.BomSize && C->Unicode==G.Encoding) C->Bom=G.BomSize;
        return true;
    }
    if (G.BomSize || (G.Confidence>=70 && G.Encoding!=XENCODING_UTF8)) {
        const char *Wide=G.Encoding==XENCODING_UTF16_LE?"utf-16le":
                         G.Encoding==XENCODING_UTF16_BE?"utf-16be":
                         G.Encoding==XENCODING_UTF32_LE?"utf-32le":
                         G.Encoding==XENCODING_UTF32_BE?"utf-32be":"utf-8";
        xwork__codec_name(Wide,C);
        C->Bom=G.BomSize;
        return true;
    }
    if (G.Encoding==XENCODING_UTF8 || !N ||
        (More && xrtUtf8Valid(xrtStrViewN((const char*)P,xwork__utf8_prefix(P,N)),NULL)))
        return xwork__codec_name("utf-8",C);
#ifdef _WIN32
    /* Only accept a legacy text sample after a strict conversion. Never
     * use a replacement character to turn arbitrary binary into text. */
    for (size_t i=0;i<N;i++)
        if (P[i]<32 && P[i]!='\r' && P[i]!='\n' && P[i]!='\t' &&
            P[i]!='\f' && !(Process && P[i]==27))
            return xwork__codec_name("utf-8",C);
    for (unsigned i=0;i<3;i++) {
        const char *Candidate=i==2?"gbk":(Process==(i==0)?"oem":"ansi");
        if (!xwork__codec_name(Candidate,C) || !C->Page) continue;
        if (i==2 && GetACP()!=936 && GetOEMCP()!=936) continue;
        if (MultiByteToWideChar(C->Page,MB_ERR_INVALID_CHARS,(const char*)P,(int)N,NULL,0)>0 ||
            (More && N>1 && IsDBCSLeadByteEx(C->Page,P[N-1]) &&
             MultiByteToWideChar(C->Page,MB_ERR_INVALID_CHARS,(const char*)P,(int)N-1,NULL,0)>0))
            return true;
    }
#else
    (void)Process;
#endif
    return xwork__codec_name("utf-8",C);
}

static uint16 xwork__text_unit(const unsigned char *P,bool BE)
{
    return (uint16)(BE ? (P[0]<<8)|P[1] : (P[1]<<8)|P[0]);
}

/* Return consumed bytes, zero on malformed or incomplete input. */
static size_t xwork__text_scalar(const xwork_text_codec *C,const unsigned char *P,size_t N,
                                  uint32 *Scalar)
{
    if (!N) return 0;
    size_t Used=0;
    if (C->Unicode==XENCODING_UTF8)
        return xrtUtf8Decode(xrtStrViewN((const char*)P,N),Scalar,&Used)==XUTF_OK?Used:0;
    uint16 Units[2];
    size_t Bytes;
    if (C->Page) {
#ifdef _WIN32
        if (P[0]<128) { *Scalar=P[0];return 1; }
        Bytes=IsDBCSLeadByteEx(C->Page,P[0])?2:1;
        if (Bytes>N || MultiByteToWideChar(C->Page,MB_ERR_INVALID_CHARS,(const char*)P,
                                           (int)Bytes,(wchar_t*)Units,2)!=1) return 0;
        *Scalar=Units[0];
        return Bytes;
#else
        return 0;
#endif
    }
    if (N<2) return 0;
    bool BE=C->Unicode==XENCODING_UTF16_BE || C->Unicode==XENCODING_UTF32_BE;
    Units[0]=xwork__text_unit(P,BE);
    if (N>=4) Units[1]=xwork__text_unit(P+2,BE);
    if (C->Unicode==XENCODING_UTF32_LE || C->Unicode==XENCODING_UTF32_BE) {
        if (N<4) return 0;
        *Scalar=((uint32)Units[BE?0:1]<<16)|Units[BE?1:0];
        return *Scalar<=0x10ffff && (*Scalar<0xd800 || *Scalar>0xdfff)?4:0;
    }
    return xrtUtf16Decode((xutf16view){Units,N>=4?2u:1u},Scalar,&Used)==XUTF_OK?Used*2:0;
}

typedef struct {
    xwork_text_codec Codec;
    xfile File;
    uint64_t Size,Position;
    size_t At,Count;
    unsigned char Data[12288];
} xwork_text_reader;

static bool xwork__text_fill(xwork_text_reader *R)
{
    uint64_t Remaining=R->Size-R->Position;
    if (R->Count-R->At>=8 || R->Count-R->At==Remaining) return true;
    size_t Want=Remaining>sizeof(R->Data)?sizeof(R->Data):(size_t)Remaining;
    R->At=0;
    return xrtReadAtFull(R->File,R->Position,R->Data,Want,&R->Count) && R->Count==Want;
}

static void xwork__text_seek(xwork_text_reader *R,uint64_t Offset)
{
    R->At=R->Count=0;
    R->Position=Offset;
}

/* Read a scalar with universal newlines. The caller may roll back by
 * retaining Position before a scalar that does not fit the preview. */
static int xwork__text_next(xwork_text_reader *R,uint32 *Scalar)
{
    if (R->Position==R->Size) return 0;
    if (!xwork__text_fill(R)) return -1;
    const unsigned char *P=R->Data+R->At;
    size_t Left=R->Count-R->At;
    size_t N=xwork__text_scalar(&R->Codec,P,Left,Scalar);
    if (!N) return -2;
    if (!*Scalar) return -3;
    if (*Scalar=='\r') {
        uint32 Next;
        size_t Extra=xwork__text_scalar(&R->Codec,P+N,Left-N,&Next);
        if (Extra && Next=='\n') N+=Extra;
        *Scalar='\n';
    }
    R->At+=N;
    R->Position+=N;
    return 1;
}
#endif
