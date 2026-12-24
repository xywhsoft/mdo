#ifndef MDO_SERVICE_JOB_H
#define MDO_SERVICE_JOB_H

#include "../../include/mdo/service_identity.h"
#include "../../include/mdo/runs.h"

typedef struct MdoServiceWork {
    char Id[33];
    bool Busy, Storage, HistoryChanged, Json, Execute;
    char Application[33], KeyId[33];
    uint32 ActiveLimit, Dispatched, Resumes;
    uint64 InputTokens, OutputTokens, Policy;
} MdoServiceWork;

bool MdoServiceResultsInit(void);
void MdoServiceResultsUnit(void);
void MdoServiceRetryResult(void);
bool MdoServiceJobCompleted(cstr Id, cstr Session);
bool MdoServiceJobRead(cstr Id, bool Result, xvalue** Record);
bool MdoServiceJobWrite(cstr Id, bool Result, const xvalue* Record);
bool MdoServicePublished(cstr Id);
bool MdoServiceSealJob(cstr Id, xvalue* Record);
bool MdoServiceWorkCheck(const MdoRunStartOptions* Options, MdoServiceWork* Work);
bool MdoServiceWorkFinish(const MdoServiceWork* Work, xwork_run_state State,
    const xwork_run_result* Result);
#endif
