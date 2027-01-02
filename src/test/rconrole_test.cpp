#include <engine/server/authmanager.h>
#include <engine/server/rcon_access.h>

#include <gtest/gtest.h>

class CRconRoleTest : public ::testing::Test
{
protected:
	CAuthManager m_Manager;
	CRconCommandAccess m_CommandAccess;
	CRconKickAccess m_KickAccess;
	const CRconRole *m_pAdmin = m_Manager.FindRole(RoleName::ADMIN);
	const CRconRole *m_pMod = m_Manager.FindRole(RoleName::MODERATOR);
	const CRconRole *m_pHelper = m_Manager.FindRole(RoleName::HELPER);
	const CRconRole *m_pDonor = nullptr;

	CRconRoleTest()
	{
		m_Manager.AddRole("donor");
		m_pDonor = m_Manager.FindRole("donor");
	}
};

TEST_F(CRconRoleTest, DefaultKickHierarchy)
{
	EXPECT_TRUE(m_KickAccess.CanKick(m_pAdmin, m_pMod));
	EXPECT_TRUE(m_KickAccess.CanKick(m_pAdmin, m_pHelper));
	EXPECT_TRUE(m_KickAccess.CanKick(m_pMod, m_pHelper));
	EXPECT_FALSE(m_KickAccess.CanKick(m_pMod, m_pAdmin));
	EXPECT_FALSE(m_KickAccess.CanKick(m_pHelper, m_pAdmin));
	EXPECT_FALSE(m_KickAccess.CanKick(m_pHelper, m_pMod));

	// equal roles can kick each other
	EXPECT_TRUE(m_KickAccess.CanKick(m_pAdmin, m_pAdmin));
	EXPECT_TRUE(m_KickAccess.CanKick(m_pMod, m_pMod));
	EXPECT_TRUE(m_KickAccess.CanKick(m_pHelper, m_pHelper));
}

TEST_F(CRconRoleTest, KickRules)
{
	// unrelated roles can not kick each other
	EXPECT_FALSE(m_KickAccess.CanKick(m_pHelper, m_pDonor));
	EXPECT_FALSE(m_KickAccess.CanKick(m_pDonor, m_pHelper));

	// moderator inherits the rule from helper
	m_KickAccess.Allow(m_pHelper, m_pDonor);
	EXPECT_TRUE(m_KickAccess.CanKick(m_pHelper, m_pDonor));
	EXPECT_TRUE(m_KickAccess.CanKick(m_pMod, m_pDonor));
	EXPECT_FALSE(m_KickAccess.CanKick(m_pDonor, m_pHelper));

	// the opposite direction is refused
	m_KickAccess.Allow(m_pDonor, m_pHelper);
	EXPECT_FALSE(m_KickAccess.CanKick(m_pDonor, m_pHelper));

	// inheriting from helper makes donor at least as powerful, which overrules the rule
	EXPECT_TRUE(m_Manager.RoleInherit("donor", RoleName::HELPER));
	EXPECT_FALSE(m_KickAccess.CanKick(m_pHelper, m_pDonor));
	EXPECT_FALSE(m_KickAccess.CanKick(m_pMod, m_pDonor));
	EXPECT_TRUE(m_Manager.RoleDeleteInherit("donor", RoleName::HELPER));

	m_KickAccess.Disallow(m_pHelper, m_pDonor);
	EXPECT_FALSE(m_KickAccess.CanKick(m_pHelper, m_pDonor));
	EXPECT_FALSE(m_KickAccess.CanKick(m_pMod, m_pDonor));
}

TEST_F(CRconRoleTest, CommandAccess)
{
	EXPECT_TRUE(m_CommandAccess.CanUse(m_pAdmin, "kick"));
	EXPECT_FALSE(m_CommandAccess.CanUse(m_pMod, "kick"));

	EXPECT_TRUE(m_CommandAccess.Allow(m_pHelper, "kick"));
	EXPECT_FALSE(m_CommandAccess.Allow(m_pHelper, "kick"));
	EXPECT_TRUE(m_CommandAccess.CanUse(m_pHelper, "kick"));
	EXPECT_TRUE(m_CommandAccess.CanUse(m_pMod, "kick"));
	EXPECT_EQ(m_CommandAccess.InheritsFrom(m_pMod, "kick"), m_pHelper);
	EXPECT_FALSE(m_CommandAccess.CanUse(m_pDonor, "kick"));
	EXPECT_FALSE(m_CommandAccess.CanUse(m_pHelper, "ban"));

	// moderator has no rule of its own
	EXPECT_FALSE(m_CommandAccess.Disallow(m_pMod, "kick"));
	EXPECT_TRUE(m_CommandAccess.Disallow(m_pHelper, "kick"));
	EXPECT_FALSE(m_CommandAccess.CanUse(m_pMod, "kick"));
}

TEST_F(CRconRoleTest, CommandsAreCaseInsensitive)
{
	EXPECT_TRUE(m_CommandAccess.Allow(m_pMod, "KICK"));
	EXPECT_TRUE(m_CommandAccess.CanUse(m_pMod, "kick"));
	EXPECT_TRUE(m_CommandAccess.Disallow(m_pMod, "kick"));
	EXPECT_FALSE(m_CommandAccess.CanUse(m_pMod, "kick"));
}

TEST_F(CRconRoleTest, RoleList)
{
	EXPECT_TRUE(m_Manager.IsRoleInList(m_pHelper, "helper"));
	EXPECT_TRUE(m_Manager.IsRoleInList(m_pMod, "helper"));
	EXPECT_TRUE(m_Manager.IsRoleInList(m_pAdmin, "helper"));
	EXPECT_FALSE(m_Manager.IsRoleInList(m_pDonor, "helper"));

	EXPECT_TRUE(m_Manager.IsRoleInList(m_pDonor, "moderator,donor"));
	EXPECT_TRUE(m_Manager.IsRoleInList(m_pMod, "moderator,donor"));
	EXPECT_FALSE(m_Manager.IsRoleInList(m_pHelper, "moderator,donor"));

	// back compat for numeric auth levels
	EXPECT_TRUE(m_Manager.IsRoleInList(m_pHelper, "1"));
	EXPECT_FALSE(m_Manager.IsRoleInList(m_pHelper, "2"));
	EXPECT_TRUE(m_Manager.IsRoleInList(m_pMod, "2"));
	EXPECT_FALSE(m_Manager.IsRoleInList(m_pMod, "3"));
	EXPECT_TRUE(m_Manager.IsRoleInList(m_pAdmin, "3"));

	EXPECT_FALSE(m_Manager.IsRoleInList(m_pAdmin, ""));
	EXPECT_FALSE(m_Manager.IsRoleInList(m_pAdmin, "does_not_exist"));
	EXPECT_TRUE(m_Manager.IsRoleInList(m_pHelper, "does_not_exist,helper"));
}

TEST_F(CRconRoleTest, SelfInheritIsRejected)
{
	EXPECT_FALSE(m_Manager.RoleInherit(RoleName::HELPER, RoleName::HELPER));
	EXPECT_FALSE(m_pHelper->IsAncestor(m_pHelper));
}
