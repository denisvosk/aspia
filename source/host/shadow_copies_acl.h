// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef HOST_SHADOW_COPIES_ACL_H
#define HOST_SHADOW_COPIES_ACL_H

#include <Windows.h>

namespace host::shadow_copies {

// For the private browse directories and the link itself, never its target.
inline bool trustedPrivateDacl(PACL dacl, PSID allowed_reader) {
    if (!dacl || !IsValidAcl(dacl)) return false;
    bool system = false, administrators = false;
    for (DWORD i = 0; i < dacl->AceCount; ++i) {
        void* raw = nullptr;
        if (!GetAce(dacl, i, &raw)) return false;
        const auto* header = static_cast<ACE_HEADER*>(raw);
        if (header->AceType != ACCESS_ALLOWED_ACE_TYPE) return false;
        const auto* ace = static_cast<ACCESS_ALLOWED_ACE*>(raw);
        PSID sid = const_cast<DWORD*>(&ace->SidStart);
        DWORD mask = ace->Mask;
        GENERIC_MAPPING mapping{FILE_GENERIC_READ, FILE_GENERIC_WRITE,
                                FILE_GENERIC_EXECUTE, FILE_ALL_ACCESS};
        MapGenericMask(&mask, &mapping);
        const bool effective = !(header->AceFlags & INHERIT_ONLY_ACE);
        // Windows can split GR/GX into an effective mapped ACE and an
        // inherit-only generic ACE. Validate both; only effective admin ACEs
        // satisfy the requirement for control of this object.
        if (IsWellKnownSid(sid, WinLocalSystemSid)) {
            system |= effective && (mask & FILE_ALL_ACCESS) == FILE_ALL_ACCESS;
        } else if (IsWellKnownSid(sid, WinBuiltinAdministratorsSid)) {
            administrators |= effective && (mask & FILE_ALL_ACCESS) == FILE_ALL_ACCESS;
        } else if (!allowed_reader || !EqualSid(sid, allowed_reader) ||
                   (mask & ~(FILE_GENERIC_READ | FILE_GENERIC_EXECUTE))) {
            return false;
        }
    }
    return system && administrators;
}

} // namespace host::shadow_copies
#endif
