/* Work on decoded UTF-8, write only after a strict byte round trip. Decisions
 * made for a read preview never grant permission to reinterpret a file. */
typedef struct {
    xwork_text_codec Codec;
    xfileinfo Before;
    char *Decoded;
    size_t Size;
    bool Exists;
} xwork_text_document;

static unsigned char *xwork__encode_text(const xwork_text_codec *C,const char *P,size_t N,
                                          size_t *Length)
{
    if (!C->Page)
        return xrtTranscode((xbytesview){(const uint8 *)P,N},XENCODING_UTF8,C->Unicode,
                             XUTF_STRICT,C->Bom!=0,Length);
    if (N>(SIZE_MAX-1u)/2u) return NULL;
    unsigned char *Out=xrtMalloc(2u*N+1u);
    if (!Out) return NULL;
    size_t Pos=0;
    while (N) {
        uint32 Scalar,Check;
        size_t Used,Bytes=0;
        if (xrtUtf8Decode(xrtStrViewN(P,N),&Scalar,&Used)!=XUTF_OK) goto failed;
        if (C->Page==936) Bytes=xcp936Encode(Scalar,Out+Pos,2);
#ifdef _WIN32
        else {
            uint16 Units[2];
            BOOL Default=FALSE;
            int Count=(int)xrtUtf16Encode(Scalar,Units);
            if (!Count) goto failed;
            int W=WideCharToMultiByte(C->Page,WC_NO_BEST_FIT_CHARS,(wchar_t *)Units,
                                      Count,(char *)Out+Pos,2,NULL,&Default);
            if (W<=0 || Default) goto failed;
            Bytes=(size_t)W;
        }
#endif
        if (!Bytes || xwork__text_scalar(C,Out+Pos,Bytes,&Check)!=Bytes || Check!=Scalar)
            goto failed;
        P+=Used;
        N-=Used;
        Pos+=Bytes;
    }
    Out[Pos]=0;
    *Length=Pos;
    return Out;
failed:
    xrtFree(Out);
    return NULL;
}

static const char *xwork__document_open(xwork_text_document *D,const char *Path,
                                         xvalue *Args,bool MustExist)
{
    const char *Name=xwork__json_text(Args,"encoding");
    bool Explicit=Name && strcmp(Name,"auto");
    if ((xwork__json_get(Args,"encoding") && !Name) || !xwork__codec_name(Name,&D->Codec))
        return "unsupported encoding; use utf-8, gbk, utf-16le/be or utf-32le/be";
    D->Exists=xrtPathStat(Path,true,&D->Before);
    if (!D->Exists && (MustExist || xrtErrorKind(xrtGetError())!=XERR_NOT_FOUND))
        return "failed to inspect original file; file unchanged";
    size_t N=0;
    unsigned char *Raw=D->Exists?xrtFileReadAll(Path,&N):NULL;
    if (D->Exists && (!Raw || D->Before.Size!=N)) {
        if (Raw) xrtFree(Raw);
        return "failed to read stable original file; file unchanged";
    }
    xwork_text_codec *C=&D->Codec;
    const char *Issue="invalid or binary input; verify encoding with read; file unchanged";
    size_t Bom=0;
    xencoding E=xrtEncodingBom((xbytesview){Raw,N},&Bom);
    if (Explicit && Bom && C->Unicode!=E) {
        Issue="encoding conflicts with original BOM; file unchanged";
        goto done;
    }
    if (!Explicit) {
        if (Bom) {
            if (!xwork__codec_probe(C,NULL,Raw,Bom,false,false)) goto done;
        } else {
            if (N && (memchr(Raw,0,N) || !xrtUtf8Valid(xrtStrViewN((const char *)Raw,N),NULL))) {
                Issue="not unambiguous UTF-8; use read and specify the verified encoding (gbk, utf-16le/be or utf-32le/be); file unchanged";
                goto done;
            }
            xwork__codec_name("utf-8",C);
        }
    }
    C->Bom=Bom;
    if (!N) {
        if (!D->Exists && !C->Page && C->Unicode!=XENCODING_UTF8) C->Bom=1;
        D->Decoded=xrtMalloc(1);
        if (D->Decoded) D->Decoded[0]=0;
    } else if (!C->Page) {
        if (C->Unicode==XENCODING_UTF8 && !Bom) {
            D->Decoded=(char *)Raw;
            Raw=NULL;
            D->Size=N;
            if (!xrtUtf8Valid(xrtStrViewN(D->Decoded,N),NULL)) goto done;
        } else {
            D->Decoded=(char *)xrtTranscode((xbytesview){Raw+Bom,N-Bom},C->Unicode,
                                             XENCODING_UTF8,XUTF_STRICT,false,&D->Size);
        }
    } else {
        if (N>(SIZE_MAX-1u)/4u) goto done;
        D->Decoded=xrtMalloc(N*4u+1u);
        if (!D->Decoded) goto done;
        for (size_t i=0;i<N;) {
            uint32 Scalar;
            size_t Step=xwork__text_scalar(C,Raw+i,N-i,&Scalar);
            if (!Step || !Scalar) goto done;
            size_t Bytes=xrtUtf8Encode(Scalar,D->Decoded+D->Size);
            if (!Bytes) goto done;
            D->Size+=Bytes;
            i+=Step;
        }
        D->Decoded[D->Size]=0;
    }
    if (!D->Decoded || memchr(D->Decoded,0,D->Size)) goto done;
    if (Raw && N) {
        size_t Size=0;
        unsigned char *Check=xwork__encode_text(C,D->Decoded,D->Size,&Size);
        bool Exact=Check && Size==N && !memcmp(Check,Raw,N);
        if (Check) xrtFree(Check);
        if (!Exact) {
            Issue="original bytes cannot round-trip in this encoding; file unchanged";
            goto done;
        }
    }
    Issue=NULL;
done:
    if (Raw) xrtFree(Raw);
    return Issue;
}

static const char *xwork__document_store(const xwork_text_document *D,const char *Path,
                                         const char *Utf8,size_t *Bytes)
{
    unsigned char *Owned=NULL;
    const char *Data=Utf8;
    *Bytes=strlen(Utf8);
    if (D->Codec.Unicode!=XENCODING_UTF8 || D->Codec.Bom) {
        Owned=xwork__encode_text(&D->Codec,Utf8,*Bytes,Bytes);
        if (!Owned)
            return "cannot encode replacement without loss in original encoding; file unchanged";
        Data=(const char *)Owned;
    }
    xfileinfo Now;
    bool Exists=xrtPathStat(Path,true,&Now);
    const xfileinfo *B=&D->Before;
    const char *Issue=NULL;
    if (Exists!=D->Exists || (Exists && (Now.Identity!=B->Identity || Now.Device!=B->Device ||
        Now.Size!=B->Size || Now.Modified!=B->Modified || Now.Changed!=B->Changed)))
        Issue="file changed while editing; read the current file before retrying";
    else if (!xwork__write_atomic_bytes(Path,Data,*Bytes)) Issue="failed to write file";
    if (Owned) xrtFree(Owned);
    return Issue;
}
