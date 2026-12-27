#include "test.h"

#include <base/net.h>

#include <engine/client/serverbrowser_ping_cache.h>
#include <engine/console.h>
#include <engine/engine.h>
#include <engine/serverbrowser.h>
#include <engine/shared/config.h>
#include <engine/storage.h>

#include <gtest/gtest.h>

#include <iterator>
#include <memory>

TEST(ServerBrowser, PingCache)
{
	CTestInfo Info;
	Info.m_DeleteTestStorageFilesOnSuccess = true;

	auto pConsole = CreateConsole(CFGFLAG_CLIENT);
	std::unique_ptr<IStorage> pStorage = Info.CreateTestStorage();
	ASSERT_NE(pStorage, nullptr) << "Error creating test storage";
	auto pPingCache = std::unique_ptr<IServerBrowserPingCache>(CreateServerBrowserPingCache(pConsole.get(), pStorage.get()));

	NETADDR Localhost4, Localhost6, OtherLocalhost4, OtherLocalhost6;
	ASSERT_FALSE(net_addr_from_str(&Localhost4, "127.0.0.1:8303"));
	ASSERT_FALSE(net_addr_from_str(&Localhost6, "[::1]:8304"));
	ASSERT_FALSE(net_addr_from_str(&OtherLocalhost4, "127.0.0.1:8305"));
	ASSERT_FALSE(net_addr_from_str(&OtherLocalhost6, "[::1]:8306"));
	EXPECT_LT(net_addr_comp(&Localhost4, &Localhost6), 0);
	NETADDR aLocalhostBoth[2] = {Localhost4, Localhost6};

	EXPECT_EQ(pPingCache->NumEntries(), 0);
	EXPECT_EQ(pPingCache->GetPing(&Localhost4, 1), -1);
	EXPECT_EQ(pPingCache->GetPing(&Localhost6, 1), -1);
	EXPECT_EQ(pPingCache->GetPing(aLocalhostBoth, 2), -1);
	EXPECT_EQ(pPingCache->GetPing(&OtherLocalhost4, 1), -1);
	EXPECT_EQ(pPingCache->GetPing(&OtherLocalhost6, 1), -1);

	pPingCache->Load();

	EXPECT_EQ(pPingCache->NumEntries(), 0);
	EXPECT_EQ(pPingCache->GetPing(&Localhost4, 1), -1);
	EXPECT_EQ(pPingCache->GetPing(&Localhost6, 1), -1);
	EXPECT_EQ(pPingCache->GetPing(aLocalhostBoth, 2), -1);
	EXPECT_EQ(pPingCache->GetPing(&OtherLocalhost4, 1), -1);
	EXPECT_EQ(pPingCache->GetPing(&OtherLocalhost6, 1), -1);

	// Newer pings overwrite older.
	pPingCache->CachePing(Localhost4, 123);
	pPingCache->CachePing(Localhost4, 234);
	pPingCache->CachePing(Localhost4, 345);
	pPingCache->CachePing(Localhost4, 456);
	pPingCache->CachePing(Localhost4, 567);
	pPingCache->CachePing(Localhost4, 678);
	pPingCache->CachePing(Localhost4, 789);
	pPingCache->CachePing(Localhost4, 890);
	pPingCache->CachePing(Localhost4, 901);
	pPingCache->CachePing(Localhost4, 135);
	pPingCache->CachePing(Localhost4, 246);
	pPingCache->CachePing(Localhost4, 357);
	pPingCache->CachePing(Localhost4, 468);
	pPingCache->CachePing(Localhost4, 579);
	pPingCache->CachePing(Localhost4, 680);
	pPingCache->CachePing(Localhost4, 791);
	pPingCache->CachePing(Localhost4, 802);
	pPingCache->CachePing(Localhost4, 913);

	EXPECT_EQ(pPingCache->NumEntries(), 1);
	EXPECT_EQ(pPingCache->GetPing(&Localhost4, 1), 913);
	EXPECT_EQ(pPingCache->GetPing(&Localhost6, 1), -1);
	EXPECT_EQ(pPingCache->GetPing(aLocalhostBoth, 2), 913);
	EXPECT_EQ(pPingCache->GetPing(&OtherLocalhost4, 1), 913);
	EXPECT_EQ(pPingCache->GetPing(&OtherLocalhost6, 1), -1);

	pPingCache->CachePing(Localhost4, 234);
	pPingCache->CachePing(Localhost6, 345);
	EXPECT_EQ(pPingCache->NumEntries(), 2);
	EXPECT_EQ(pPingCache->GetPing(&Localhost4, 1), 234);
	EXPECT_EQ(pPingCache->GetPing(&Localhost6, 1), 345);
	EXPECT_EQ(pPingCache->GetPing(aLocalhostBoth, 2), 234);
	EXPECT_EQ(pPingCache->GetPing(&OtherLocalhost4, 1), 234);
	EXPECT_EQ(pPingCache->GetPing(&OtherLocalhost6, 1), 345);

	// Port doesn't matter for overwriting.
	pPingCache->CachePing(Localhost4, 1337);
	EXPECT_EQ(pPingCache->NumEntries(), 2);
	EXPECT_EQ(pPingCache->GetPing(&Localhost4, 1), 1337);
	EXPECT_EQ(pPingCache->GetPing(&Localhost6, 1), 345);
	EXPECT_EQ(pPingCache->GetPing(aLocalhostBoth, 2), 345);
	EXPECT_EQ(pPingCache->GetPing(&OtherLocalhost4, 1), 1337);
	EXPECT_EQ(pPingCache->GetPing(&OtherLocalhost6, 1), 345);

	pPingCache.reset(CreateServerBrowserPingCache(pConsole.get(), pStorage.get()));

	// Persistence.
	pPingCache->Load();
	EXPECT_EQ(pPingCache->NumEntries(), 2);
	EXPECT_EQ(pPingCache->GetPing(&Localhost4, 1), 1337);
	EXPECT_EQ(pPingCache->GetPing(&Localhost6, 1), 345);
	EXPECT_EQ(pPingCache->GetPing(aLocalhostBoth, 2), 345);
	EXPECT_EQ(pPingCache->GetPing(&OtherLocalhost4, 1), 1337);
	EXPECT_EQ(pPingCache->GetPing(&OtherLocalhost6, 1), 345);
}

static CServerInfo MakeSearchServerInfo(const char *pName, const char *pMap, const char *pGameType)
{
	CServerInfo Info = {};
	str_copy(Info.m_aName, pName);
	str_copy(Info.m_aMap, pMap);
	str_copy(Info.m_aGameType, pGameType);
	return Info;
}

static void AddSearchClient(CServerInfo &Info, const char *pName, const char *pClan)
{
	CServerInfo::CClient Client = {};
	str_copy(Client.m_aName, pName);
	str_copy(Client.m_aClan, pClan);
	Info.m_vClients.push_back(Client);
}

TEST(ServerBrowser, QuickSearchTokenization)
{
	class CToken
	{
	public:
		char m_aText[IServerBrowser::SEARCH_TOKEN_MAX_LENGTH] = {};
		bool m_Exact = false;
	};
	auto Tokenize = [](const char *pSearchString, CToken *pOut, int MaxOut) {
		int Num = 0;
		ForEachServerBrowserSearchGroup(pSearchString, [&](const char *pGroup, int GroupLen) {
			ForEachServerBrowserSearchCondition(pGroup, GroupLen, [&](const char *pCondition, bool Exact) {
				if(Num < MaxOut)
				{
					str_copy(pOut[Num].m_aText, pCondition);
					pOut[Num].m_Exact = Exact;
					Num++;
				}
			});
		});
		return Num;
	};

	CToken aTokens[16];

	// ';' splits OR-groups, '&' splits AND-conditions, inner spaces are preserved.
	int Num = Tokenize("copy love box & nameless tee & zero ; kobra & foo", aTokens, std::size(aTokens));
	ASSERT_EQ(Num, 5);
	EXPECT_STREQ(aTokens[0].m_aText, "copy love box");
	EXPECT_FALSE(aTokens[0].m_Exact);
	EXPECT_STREQ(aTokens[1].m_aText, "nameless tee");
	EXPECT_FALSE(aTokens[1].m_Exact);
	EXPECT_STREQ(aTokens[2].m_aText, "zero");
	EXPECT_FALSE(aTokens[2].m_Exact);
	EXPECT_STREQ(aTokens[3].m_aText, "kobra");
	EXPECT_FALSE(aTokens[3].m_Exact);
	EXPECT_STREQ(aTokens[4].m_aText, "foo");
	EXPECT_FALSE(aTokens[4].m_Exact);

	// Whitespace around both operators is trimmed, empty tokens and groups are skipped.
	Num = Tokenize(" a & b ; c&d ;; & ;  ", aTokens, std::size(aTokens));
	ASSERT_EQ(Num, 4);
	EXPECT_STREQ(aTokens[0].m_aText, "a");
	EXPECT_STREQ(aTokens[1].m_aText, "b");
	EXPECT_STREQ(aTokens[2].m_aText, "c");
	EXPECT_STREQ(aTokens[3].m_aText, "d");

	// Quotes request an exact match and preserve inner spaces.
	Num = Tokenize("\"nameless tee\" & kobra", aTokens, std::size(aTokens));
	ASSERT_EQ(Num, 2);
	EXPECT_STREQ(aTokens[0].m_aText, "nameless tee");
	EXPECT_TRUE(aTokens[0].m_Exact);
	EXPECT_STREQ(aTokens[1].m_aText, "kobra");
	EXPECT_FALSE(aTokens[1].m_Exact);

	// Trailing operators while typing.
	Num = Tokenize("solo & ", aTokens, std::size(aTokens));
	ASSERT_EQ(Num, 1);
	EXPECT_STREQ(aTokens[0].m_aText, "solo");

	// A lone quote must not be treated as an exact phrase.
	Num = Tokenize("\"", aTokens, std::size(aTokens));
	ASSERT_EQ(Num, 1);
	EXPECT_STREQ(aTokens[0].m_aText, "\"");
	EXPECT_FALSE(aTokens[0].m_Exact);

	EXPECT_EQ(Tokenize("", aTokens, std::size(aTokens)), 0);
	EXPECT_EQ(Tokenize(" ; & ", aTokens, std::size(aTokens)), 0);
}

TEST(ServerBrowser, QuickSearchMatches)
{
	CServerInfo Info = MakeSearchServerInfo("Copy love box & nameless tee", "Kobra 2", "DDNet");
	AddSearchClient(Info, "zero", "foo");
	AddSearchClient(Info, "(connecting)", "");

	// All AND-conditions of the first group match across name and player name.
	int QuickSearchHit = 0;
	EXPECT_TRUE(ServerBrowserMatchesSearch(Info, "copy love box & nameless tee & zero ; kobra & foo", true, &QuickSearchHit));
	EXPECT_TRUE(QuickSearchHit & IServerBrowser::QUICK_SERVERNAME);
	EXPECT_TRUE(QuickSearchHit & IServerBrowser::QUICK_PLAYER);

	// Second OR-group matches across map and player clan.
	QuickSearchHit = 0;
	EXPECT_TRUE(ServerBrowserMatchesSearch(Info, "missing & nameless tee ; kobra & foo", true, &QuickSearchHit));
	EXPECT_TRUE(QuickSearchHit & IServerBrowser::QUICK_MAPNAME);
	EXPECT_TRUE(QuickSearchHit & IServerBrowser::QUICK_PLAYER);

	// Partial matches in both groups are not enough.
	EXPECT_FALSE(ServerBrowserMatchesSearch(Info, "copy love box & missing ; kobra & missing", true));

	// Single token OR and game type matching (case-insensitive).
	EXPECT_TRUE(ServerBrowserMatchesSearch(Info, "KOBRA 2", true));
	EXPECT_TRUE(ServerBrowserMatchesSearch(Info, "ddnet", true));

	// Exact quoted phrases are case-sensitive; they can be combined with '&'.
	EXPECT_TRUE(ServerBrowserMatchesSearch(Info, "\"Kobra 2\" & foo", true));
	EXPECT_FALSE(ServerBrowserMatchesSearch(Info, "\"kobra 2\" & foo", true));
	EXPECT_FALSE(ServerBrowserMatchesSearch(Info, "\"Kobra 2\" & missing", true));

	// Connecting players follow the configured filter.
	EXPECT_FALSE(ServerBrowserMatchesSearch(Info, "(connecting)", true));
	EXPECT_TRUE(ServerBrowserMatchesSearch(Info, "(connecting)", false));

	// Trailing/empty operators and empty search strings do not filter out servers.
	CServerInfo Solo = MakeSearchServerInfo("Solo", "Kobra 2", "DDNet");
	EXPECT_TRUE(ServerBrowserMatchesSearch(Solo, "solo & ", true));
	EXPECT_FALSE(ServerBrowserMatchesSearch(Info, "solo & ", true));
	EXPECT_TRUE(ServerBrowserMatchesSearch(Info, " & ; ", true));
	EXPECT_TRUE(ServerBrowserMatchesSearch(Info, "", true));
}

TEST(ServerBrowser, QuickSearchHighlights)
{
	const char *pText = "Copy love box & nameless tee";
	CServerBrowserSearchHighlight aHighlights[16];

	// All matching '&' sub-tokens are highlighted in text order.
	int Num = ServerBrowserSearchHighlights(pText, "copy love box & nameless tee & zero ; kobra", aHighlights, std::size(aHighlights));
	ASSERT_EQ(Num, 2);
	EXPECT_EQ(aHighlights[0].m_pStart, pText);
	EXPECT_EQ(aHighlights[0].m_Len, 13);
	EXPECT_EQ(str_comp_num(aHighlights[0].m_pStart, "Copy love box", 13), 0);
	EXPECT_EQ(str_comp_num(aHighlights[1].m_pStart, "nameless tee", 12), 0);
	EXPECT_EQ(aHighlights[1].m_Len, 12);

	// Quoted exact phrase only highlights on a whole-text match.
	const char *pMap = "Kobra 2";
	Num = ServerBrowserSearchHighlights(pMap, "\"Kobra 2\" & foo", aHighlights, std::size(aHighlights));
	ASSERT_EQ(Num, 1);
	EXPECT_EQ(aHighlights[0].m_pStart, pMap);
	EXPECT_EQ(aHighlights[0].m_Len, 7);
	EXPECT_EQ(ServerBrowserSearchHighlights(pMap, "\"kobra 2\"", aHighlights, std::size(aHighlights)), 0);

	// Overlapping matches are reduced to a single range.
	Num = ServerBrowserSearchHighlights(pMap, "kobra & kobra 2", aHighlights, std::size(aHighlights));
	ASSERT_EQ(Num, 1);
	EXPECT_EQ(aHighlights[0].m_Len, 7);

	// Trailing/empty operators.
	EXPECT_EQ(ServerBrowserSearchHighlights("Solo", "solo & ", aHighlights, std::size(aHighlights)), 1);
	EXPECT_EQ(ServerBrowserSearchHighlights("Solo", " ; & ", aHighlights, std::size(aHighlights)), 0);
}

TEST(ServerBrowser, QuickSearchEscaping)
{
	class CToken
	{
	public:
		char m_aText[IServerBrowser::SEARCH_TOKEN_MAX_LENGTH] = {};
		bool m_Exact = false;
	};
	auto Tokenize = [](const char *pSearchString, CToken *pOut, int MaxOut) {
		int Num = 0;
		ForEachServerBrowserSearchGroup(pSearchString, [&](const char *pGroup, int GroupLen) {
			ForEachServerBrowserSearchCondition(pGroup, GroupLen, [&](const char *pCondition, bool Exact) {
				if(Num < MaxOut)
				{
					str_copy(pOut[Num].m_aText, pCondition);
					pOut[Num].m_Exact = Exact;
					Num++;
				}
			});
		});
		return Num;
	};

	CToken aTokens[16];

	// Escaped operators become literal characters instead of separators.
	int Num = Tokenize("Tom \\& Jerry", aTokens, std::size(aTokens));
	ASSERT_EQ(Num, 1);
	EXPECT_STREQ(aTokens[0].m_aText, "Tom & Jerry");
	EXPECT_FALSE(aTokens[0].m_Exact);

	Num = Tokenize("Tom \\; Jerry", aTokens, std::size(aTokens));
	ASSERT_EQ(Num, 1);
	EXPECT_STREQ(aTokens[0].m_aText, "Tom ; Jerry");

	Num = Tokenize("C:\\\\folder", aTokens, std::size(aTokens));
	ASSERT_EQ(Num, 1);
	EXPECT_STREQ(aTokens[0].m_aText, "C:\\folder");

	// A lone backslash before other characters stays literal.
	Num = Tokenize("a\\b", aTokens, std::size(aTokens));
	ASSERT_EQ(Num, 1);
	EXPECT_STREQ(aTokens[0].m_aText, "a\\b");

	// Escaped and unescaped operators combined across both nesting levels.
	Num = Tokenize("a\\&b & c\\;d ; e\\\\f & \\\\", aTokens, std::size(aTokens));
	ASSERT_EQ(Num, 4);
	EXPECT_STREQ(aTokens[0].m_aText, "a&b");
	EXPECT_STREQ(aTokens[1].m_aText, "c;d");
	EXPECT_STREQ(aTokens[2].m_aText, "e\\f");
	EXPECT_STREQ(aTokens[3].m_aText, "\\");

	// Escapes inside quotes are resolved before exact matching.
	Num = Tokenize("\"Tom \\& Jerry\" & kobra", aTokens, std::size(aTokens));
	ASSERT_EQ(Num, 2);
	EXPECT_STREQ(aTokens[0].m_aText, "Tom & Jerry");
	EXPECT_TRUE(aTokens[0].m_Exact);
	EXPECT_STREQ(aTokens[1].m_aText, "kobra");

	// A trailing lone backslash is kept literal (never escapes the NUL terminator).
	Num = Tokenize("a\\", aTokens, std::size(aTokens));
	ASSERT_EQ(Num, 1);
	EXPECT_STREQ(aTokens[0].m_aText, "a\\");

	// Matching: escaped operators search for the literal characters.
	CServerInfo Info = MakeSearchServerInfo("Tom & Jerry; C:\\folder", "Kobra 2", "DDNet");
	AddSearchClient(Info, "zero", "foo");

	EXPECT_TRUE(ServerBrowserMatchesSearch(Info, "Tom \\& Jerry", true));
	EXPECT_TRUE(ServerBrowserMatchesSearch(Info, "\"Tom \\& Jerry\\; C:\\\\folder\"", true));
	EXPECT_FALSE(ServerBrowserMatchesSearch(Info, "\"Tom & Jerry; C:\\folder\"", true));
	EXPECT_TRUE(ServerBrowserMatchesSearch(Info, "Jerry\\; C:\\\\folder", true));
	EXPECT_TRUE(ServerBrowserMatchesSearch(Info, "C:\\\\folder", true));
	EXPECT_TRUE(ServerBrowserMatchesSearch(Info, "\\ & Tom \\& Jerry", true));
	EXPECT_FALSE(ServerBrowserMatchesSearch(Info, "Tom \\& Jerry & missing", true));
	EXPECT_TRUE(ServerBrowserMatchesSearch(Info, "Tom \\& Jerry & missing ; kobra & foo", true));

	// Highlighting uses the unescaped literal characters.
	CServerBrowserSearchHighlight aHighlights[16];
	const char *pName = "Tom & Jerry; C:\\folder";
	int NumHighlights = ServerBrowserSearchHighlights(pName, "Tom \\& Jerry", aHighlights, std::size(aHighlights));
	ASSERT_EQ(NumHighlights, 1);
	EXPECT_EQ(aHighlights[0].m_pStart, pName);
	EXPECT_EQ(aHighlights[0].m_Len, 11);

	NumHighlights = ServerBrowserSearchHighlights(pName, "Jerry\\; C:\\\\folder & Kobra", aHighlights, std::size(aHighlights));
	ASSERT_EQ(NumHighlights, 1);
	EXPECT_EQ(str_comp_num(aHighlights[0].m_pStart, "Jerry; C:\\folder", 16), 0);
	EXPECT_EQ(aHighlights[0].m_Len, 16);

	NumHighlights = ServerBrowserSearchHighlights("Tom & Jerry", "Tom & Jerry", aHighlights, std::size(aHighlights));
	ASSERT_EQ(NumHighlights, 2);
	EXPECT_EQ(aHighlights[0].m_Len, 3);
	EXPECT_EQ(aHighlights[1].m_Len, 5);
}
