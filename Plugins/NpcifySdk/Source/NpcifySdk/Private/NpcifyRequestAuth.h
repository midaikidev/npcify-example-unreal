#pragma once

#include "Interfaces/IHttpRequest.h"

#include <string>

inline void SetNpcifyRequestAuth(const TSharedRef<IHttpRequest, ESPMode::ThreadSafe>& Request, const std::string& Token)
{
    if (!Token.empty())
    {
        const FString TokenStr = UTF8_TO_TCHAR(Token.c_str());
        Request->SetHeader(TEXT("Authorization"), FString::Printf(TEXT("Bearer %s"), *TokenStr));
        Request->SetHeader(TEXT("X-API-Token"), TokenStr);
        Request->SetHeader(TEXT("X-Npcify-Integration"), TEXT("unreal"));
    }
}
