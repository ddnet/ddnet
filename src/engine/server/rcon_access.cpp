#include "rcon_access.h"

#include "authmanager.h"

#include <base/log.h>
#include <base/str.h>

#include <algorithm>

bool CRconCommandAccess::HasRule(const CRconRole *pRole, const char *pCommand) const
{
	return std::any_of(m_vRules.begin(), m_vRules.end(), [&](const CRule &Rule) {
		return Rule.m_pRole == pRole && str_comp_nocase(Rule.m_Command.c_str(), pCommand) == 0;
	});
}

bool CRconCommandAccess::Allow(const CRconRole *pRole, const char *pCommand)
{
	if(pRole->IsAdmin() || HasRule(pRole, pCommand))
		return false;

	m_vRules.push_back({pCommand, pRole});
	return true;
}

bool CRconCommandAccess::Disallow(const CRconRole *pRole, const char *pCommand)
{
	return std::erase_if(m_vRules, [&](const CRule &Rule) {
		return Rule.m_pRole == pRole && str_comp_nocase(Rule.m_Command.c_str(), pCommand) == 0;
	}) > 0;
}

bool CRconCommandAccess::CanUse(const CRconRole *pRole, const char *pCommand) const
{
	if(pRole->IsAdmin())
		return true;
	return std::any_of(m_vRules.begin(), m_vRules.end(), [&](const CRule &Rule) {
		return str_comp_nocase(Rule.m_Command.c_str(), pCommand) == 0 && pRole->Includes(Rule.m_pRole);
	});
}

const CRconRole *CRconCommandAccess::InheritsFrom(const CRconRole *pRole, const char *pCommand) const
{
	for(const CRconRole *pParent : pRole->Parents())
	{
		if(CanUse(pParent, pCommand))
			return pParent;
	}
	return nullptr;
}

void CRconCommandAccess::LogRole(const CRconRole *pRole, size_t MaxLineLength) const
{
	if(pRole->IsAdmin())
	{
		log_info("server", "The admin role has access to all commands and configs");
		return;
	}

	std::string Line;
	for(const CRule &Rule : m_vRules)
	{
		if(Rule.m_pRole != pRole)
			continue;
		if(!Line.empty() && Line.size() + Rule.m_Command.size() + 2 >= MaxLineLength)
		{
			log_info("server", "%s", Line.c_str());
			Line.clear();
		}
		if(!Line.empty())
			Line += ", ";
		Line += Rule.m_Command;
	}
	if(!Line.empty())
		log_info("server", "%s", Line.c_str());

	for(const CRconRole *pParent : pRole->Parents())
	{
		if(std::any_of(m_vRules.begin(), m_vRules.end(), [&](const CRule &Rule) { return Rule.m_pRole == pParent; }))
			log_info("server", "Commands inherited from role '%s':", pParent->Name());
		LogRole(pParent, MaxLineLength);
	}
}

void CRconKickAccess::Allow(const CRconRole *pKicker, const CRconRole *pKicked)
{
	if(CanKick(pKicked, pKicker))
	{
		log_error("auth", "Failed to grant kick power because '%s' can already kick '%s'", pKicked->Name(), pKicker->Name());
		return;
	}
	if(CanKick(pKicker, pKicked))
	{
		log_warn("auth", "Role '%s' could already kick '%s'", pKicker->Name(), pKicked->Name());
		return;
	}

	m_vRules.push_back({pKicker, pKicked});
}

void CRconKickAccess::Disallow(const CRconRole *pKicker, const CRconRole *pKicked)
{
	std::erase_if(m_vRules, [&](const CRule &Rule) {
		return Rule.m_pKicker == pKicker && Rule.m_pKicked == pKicked;
	});

	if(CanKick(pKicker, pKicked))
		log_warn("auth", "Role '%s' still inherits the power to kick '%s'", pKicker->Name(), pKicked->Name());
}

bool CRconKickAccess::CanKick(const CRconRole *pKicker, const CRconRole *pKicked) const
{
	// equal roles can kick each other
	if(pKicker->Includes(pKicked))
		return true;
	if(pKicked->Includes(pKicker))
		return false;
	return std::any_of(m_vRules.begin(), m_vRules.end(), [&](const CRule &Rule) {
		// a role that inherits from the kicker after the rule was added is at least as powerful
		return Rule.m_pKicked == pKicked && pKicker->Includes(Rule.m_pKicker) && !pKicked->Includes(Rule.m_pKicker);
	});
}
