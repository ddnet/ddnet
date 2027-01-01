#ifndef ENGINE_SERVER_RCON_ACCESS_H
#define ENGINE_SERVER_RCON_ACCESS_H

#include <cstddef>
#include <string>
#include <vector>

class CRconRole;

// Knows which roles can use which rcon commands.
// Roles know nothing about commands and the console knows nothing about roles.
class CRconCommandAccess
{
	class CRule
	{
	public:
		std::string m_Command;
		const CRconRole *m_pRole;
	};
	std::vector<CRule> m_vRules;

	bool HasRule(const CRconRole *pRole, const char *pCommand) const;

public:
	// returns false if the role itself already had access, ignoring inherited access
	bool Allow(const CRconRole *pRole, const char *pCommand);

	// returns false if the role itself had no access, ignoring inherited access
	bool Disallow(const CRconRole *pRole, const char *pCommand);

	bool CanUse(const CRconRole *pRole, const char *pCommand) const;

	// the direct parent that gives *pRole* access to the command or nullptr
	const CRconRole *InheritsFrom(const CRconRole *pRole, const char *pCommand) const;

	void LogRole(const CRconRole *pRole, size_t MaxLineLength) const;
};

// Knows which roles can kick which other roles in addition to the roles they inherit from.
class CRconKickAccess
{
	class CRule
	{
	public:
		const CRconRole *m_pKicker;
		const CRconRole *m_pKicked;
	};
	std::vector<CRule> m_vRules;

public:
	void Allow(const CRconRole *pKicker, const CRconRole *pKicked);
	void Disallow(const CRconRole *pKicker, const CRconRole *pKicked);

	bool CanKick(const CRconRole *pKicker, const CRconRole *pKicked) const;
};

#endif // ENGINE_SERVER_RCON_ACCESS_H
