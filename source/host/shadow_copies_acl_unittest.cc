// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#include "host/shadow_copies_acl.h"
#include <sddl.h>
#include <gtest/gtest.h>
#include <string>

namespace host::shadow_copies {
namespace {
constexpr wchar_t kReader[] = L"S-1-5-21-111111111-222222222-333333333-1000";
constexpr wchar_t kAdmins[] = L"(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)";

bool accepts(const std::wstring& aces, bool allow_reader = true) {
    PSECURITY_DESCRIPTOR security = nullptr;
    PSID reader = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            (L"O:BAG:BAD:P" + aces).c_str(), SDDL_REVISION_1, &security, nullptr)) {
        ADD_FAILURE() << "Invalid test security descriptor";
        return false;
    }
    const bool sid_ok = ConvertStringSidToSidW(kReader, &reader) != FALSE;
    PACL dacl = nullptr;
    BOOL present = FALSE, defaulted = FALSE;
    const bool valid = sid_ok && GetSecurityDescriptorDacl(security, &present, &dacl, &defaulted) && present;
    const bool result = valid && trustedPrivateDacl(dacl, allow_reader ? reader : nullptr);
    LocalFree(reader);
    LocalFree(security);
    return result;
}
std::wstring readerAce(const wchar_t* flags, const wchar_t* rights) {
    return std::wstring(L"(A;") + flags + L";" + rights + L";;;" + kReader + L")";
}
}

TEST(ShadowCopiesAcl, AcceptsWindows7SplitReadExecuteAce) {
    // Effective 0x1200a9 plus OICIIO GXGR, as returned by DIABLO.
    EXPECT_TRUE(accepts(std::wstring(kAdmins) + readerAce(L"", L"0x1200a9") +
                        readerAce(L"OICIIO", L"GXGR")));
    EXPECT_TRUE(accepts(std::wstring(kAdmins) + readerAce(L"OICI", L"GRGX")));
    EXPECT_TRUE(accepts(kAdmins, false));
}
TEST(ShadowCopiesAcl, RejectsReaderMutationsEvenWhenInheritOnly) {
    for (const auto* flags : {L"", L"OICIIO"}) {
        for (const auto* rights : {L"GW", L"GA", L"WD", L"WO", L"SD", L"DC",
                                   L"0x2", L"0x4", L"0x10", L"0x100", L"0x2000000"}) {
            EXPECT_FALSE(accepts(std::wstring(kAdmins) + readerAce(flags, rights)));
        }
    }
}
TEST(ShadowCopiesAcl, RejectsOtherReadersAndMissingEffectiveAdministratorControl) {
    EXPECT_FALSE(accepts(std::wstring(kAdmins) + L"(A;OICIIO;GRGX;;;WD)"));
    EXPECT_FALSE(accepts(std::wstring(kAdmins) + readerAce(L"OICIIO", L"GRGX"), false));
    EXPECT_FALSE(accepts(L"(A;OICI;FA;;;SY)(A;OICIIO;FA;;;BA)"));
    EXPECT_FALSE(accepts(L"(A;OICIIO;FA;;;SY)(A;OICI;FA;;;BA)"));
    EXPECT_FALSE(accepts(L"(A;OICI;FA;;;SY)(A;OICI;GR;;;BA)"));
    EXPECT_FALSE(accepts(std::wstring(kAdmins) + L"(D;;GW;;;WD)"));
    EXPECT_FALSE(trustedPrivateDacl(nullptr, nullptr));
}
} // namespace host::shadow_copies
