/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */

#include "chat.h"

#include <base/color.h>
#include <base/io.h>
#include <base/log.h>
#include <base/log_color.h>
#include <base/time.h>

#include <engine/editor.h>
#include <engine/graphics.h>
#include <engine/keys.h>
#include <engine/shared/config.h>
#include <engine/shared/csv.h>
#include <engine/textrender.h>

#include <generated/protocol.h>
#include <generated/protocol7.h>

#include <game/client/animstate.h>
#include <game/client/components/censor.h>
#include <game/client/components/scoreboard.h>
#include <game/client/components/skins.h>
#include <game/client/components/sounds.h>
#include <game/client/gameclient.h>
#include <game/localization.h>

char CChat::ms_aDisplayText[MAX_CHAT_LENGTH] = "";

CChat::CLine::CLine()
{
	m_TextContainerIndex.Reset();
	m_QuadContainerIndex = -1;
}

void CChat::CLine::Reset(CChat &This)
{
	This.TextRender()->DeleteTextContainer(m_TextContainerIndex);
	This.Graphics()->DeleteQuadContainer(m_QuadContainerIndex);
	This.TextRender()->DeleteTextContainer(m_PrefixSelectionContainerIndex);
	This.TextRender()->DeleteTextContainer(m_BodySelectionContainerIndex);
	m_SelectionStartChar = -1;
	m_SelectionEndChar = -1;
	m_Initialized = false;
	m_Id = 0;
	m_Time = 0;
	m_aText[0] = '\0';
	m_aName[0] = '\0';
	m_Friend = false;
	m_TimesRepeated = 0;
	m_pManagedTeeRenderInfo = nullptr;
}

CChat::CChat()
{
	m_Mode = MODE_NONE;

	m_Input.SetCalculateOffsetCallback([this]() { return m_IsInputCensored; });
	m_Input.SetDisplayTextCallback([this](char *pStr, size_t NumChars) {
		m_IsInputCensored = false;
		if(
			g_Config.m_ClStreamerMode &&
			(str_startswith(pStr, "/login ") ||
				str_startswith(pStr, "/register ") ||
				str_startswith(pStr, "/code ") ||
				str_startswith(pStr, "/timeout ") ||
				str_startswith(pStr, "/save ") ||
				str_startswith(pStr, "/load ")))
		{
			bool Censor = false;
			const size_t NumLetters = std::min(NumChars, sizeof(ms_aDisplayText) - 1);
			for(size_t i = 0; i < NumLetters; ++i)
			{
				if(Censor)
					ms_aDisplayText[i] = '*';
				else
					ms_aDisplayText[i] = pStr[i];
				if(pStr[i] == ' ')
				{
					Censor = true;
					m_IsInputCensored = true;
				}
			}
			ms_aDisplayText[NumLetters] = '\0';
			return ms_aDisplayText;
		}
		return pStr;
	});
}

void CChat::RegisterCommand(const char *pName, const char *pParams, const char *pHelpText)
{
	// Don't allow duplicate commands.
	for(const auto &Command : m_vServerCommands)
		if(str_comp(Command.m_aName, pName) == 0)
			return;

	m_vServerCommands.emplace_back(pName, pParams, pHelpText);
	m_ServerCommandsNeedSorting = true;
}

void CChat::UnregisterCommand(const char *pName)
{
	m_vServerCommands.erase(std::remove_if(m_vServerCommands.begin(), m_vServerCommands.end(), [pName](const CCommand &Command) { return str_comp(Command.m_aName, pName) == 0; }), m_vServerCommands.end());
}

void CChat::RebuildChat()
{
	for(auto &Line : m_aLines)
	{
		if(!Line.m_Initialized)
			continue;
		TextRender()->DeleteTextContainer(Line.m_TextContainerIndex);
		Graphics()->DeleteQuadContainer(Line.m_QuadContainerIndex);
		ClearLineSelection(Line);
		// recalculate sizes
		Line.m_aYOffset[0] = -1.0f;
		Line.m_aYOffset[1] = -1.0f;
	}
}

void CChat::ClearLines()
{
	for(auto &Line : m_aLines)
		Line.Reset(*this);
	m_NumLines = 0;
	m_ScrollOffset = 0;
	ResetSelection();
	m_PrevScoreBoardShowed = false;
	m_PrevShowChat = false;
}

vec2 CChat::ChatMousePos() const
{
	return Ui()->MousePos() * (300.0f / Ui()->Screen()->h);
}

const char *CChat::LineMessageText(const CLine &Line, char *pBuf, size_t BufSize) const
{
	if(Config()->m_ClStreamerMode && Line.m_ClientId == SERVER_MSG)
	{
		if(str_startswith(Line.m_aText, "Team save in progress. You'll be able to load with '/load ") && str_endswith(Line.m_aText, "'"))
			return "Team save in progress. You'll be able to load with '/load *** *** ***'";
		if(str_startswith(Line.m_aText, "Team save in progress. You'll be able to load with '/load") && str_endswith(Line.m_aText, "if it fails"))
			return "Team save in progress. You'll be able to load with '/load *** *** ***' if save is successful or with '/load *** *** ***' if it fails";
		if(str_startswith(Line.m_aText, "Team successfully saved by ") && str_endswith(Line.m_aText, " to continue"))
			return "Team successfully saved by ***. Use '/load *** *** ***' to continue";
	}
	str_copy(pBuf, Line.m_aText, BufSize);
	return pBuf;
}

void CChat::LinePrefixText(const CLine &Line, char *pBuf, size_t BufSize) const
{
	const bool HasName = Line.m_ClientId >= 0 && Line.m_aName[0] != '\0';
	char aClientId[16] = "";
	if(g_Config.m_ClShowIds && HasName)
		GameClient()->FormatClientId(Line.m_ClientId, aClientId, EClientIdFormat::INDENT_AUTO);

	char aCount[12];
	if(Line.m_ClientId < 0)
		str_format(aCount, sizeof(aCount), "[%d] ", Line.m_TimesRepeated + 1);
	else
		str_format(aCount, sizeof(aCount), " [%d]", Line.m_TimesRepeated + 1);

	pBuf[0] = '\0';
	if(HasName && Line.m_Friend && g_Config.m_ClMessageFriend)
		str_append(pBuf, "♥ ", BufSize);
	str_append(pBuf, aClientId, BufSize);
	str_append(pBuf, Line.m_aName, BufSize);
	if(Line.m_TimesRepeated > 0)
		str_append(pBuf, aCount, BufSize);
	if(HasName)
		str_append(pBuf, ": ", BufSize);
}

void CChat::LineSelectionText(const CLine &Line, char *pBuf, size_t BufSize) const
{
	LinePrefixText(Line, pBuf, BufSize);
	char aText[MAX_CHAT_LENGTH];
	str_append(pBuf, LineMessageText(Line, aText, sizeof(aText)), BufSize);
}

void CChat::ClearLineSelection(CLine &Line) const
{
	TextRender()->DeleteTextContainer(Line.m_PrefixSelectionContainerIndex);
	TextRender()->DeleteTextContainer(Line.m_BodySelectionContainerIndex);
	Line.m_SelectionStartChar = -1;
	Line.m_SelectionEndChar = -1;
}

void CChat::ResetSelection()
{
	m_Selecting = false;
	m_SelectionJustReleased = false;
	m_vSelectionRanges.clear();
	for(auto &Line : m_aLines)
		ClearLineSelection(Line);
}

void CChat::PrepareSelectionCursors(const CLine &Line, vec2 TextPos, float LineWidth, float RealMsgPaddingTee, bool IsScoreBoardOpen, CTextCursor &PrefixCursor, CTextCursor &BodyCursor) const
{
	const bool HasName = Line.m_ClientId >= 0 && Line.m_aName[0] != '\0';
	const float ChatFontSize = FontSize();

	PrefixCursor.SetPosition(TextPos);
	PrefixCursor.m_FontSize = ChatFontSize;
	PrefixCursor.m_LineWidth = LineWidth;
	if(HasName)
		PrefixCursor.m_X += RealMsgPaddingTee;

	char aClientId[16] = "";
	if(g_Config.m_ClShowIds && HasName)
		GameClient()->FormatClientId(Line.m_ClientId, aClientId, EClientIdFormat::INDENT_AUTO);

	char aCount[12];
	if(Line.m_ClientId < 0)
		str_format(aCount, sizeof(aCount), "[%d] ", Line.m_TimesRepeated + 1);
	else
		str_format(aCount, sizeof(aCount), " [%d]", Line.m_TimesRepeated + 1);

	CTextCursor MeasureCursor;
	MeasureCursor.SetPosition(TextPos);
	MeasureCursor.m_FontSize = ChatFontSize;
	MeasureCursor.m_Flags = 0;
	MeasureCursor.m_LineWidth = LineWidth;
	if(HasName)
	{
		MeasureCursor.m_X += RealMsgPaddingTee;
		if(Line.m_Friend && g_Config.m_ClMessageFriend)
			TextRender()->TextEx(&MeasureCursor, "♥ ");
	}
	TextRender()->TextEx(&MeasureCursor, aClientId);
	TextRender()->TextEx(&MeasureCursor, Line.m_aName);
	if(Line.m_TimesRepeated > 0)
		TextRender()->TextEx(&MeasureCursor, aCount);
	if(HasName)
		TextRender()->TextEx(&MeasureCursor, ": ");

	BodyCursor = MeasureCursor;
	BodyCursor.m_Flags = TEXTFLAG_RENDER;
	BodyCursor.m_GlyphCount = 0;
	BodyCursor.m_CharCount = 0;
	BodyCursor.m_LongestLineWidth = 0.0f;
	if(!IsScoreBoardOpen && !g_Config.m_ClChatOld)
	{
		BodyCursor.m_StartX = MeasureCursor.m_X;
		BodyCursor.m_LineWidth -= MeasureCursor.m_LongestLineWidth;
	}
}

bool CChat::CalculateSegmentRange(CTextCursor Cursor, const char *pText, int Length, const vec2 &PressMouse, const vec2 &ReleaseMouse, int &RangeStart, int &RangeEnd)
{
	Cursor.m_Flags = TEXTFLAG_RENDER;
	Cursor.m_CalculateSelectionMode = TEXT_CURSOR_SELECTION_MODE_CALCULATE;
	Cursor.m_PressMouse = PressMouse;
	Cursor.m_ReleaseMouse = ReleaseMouse;

	const ColorRGBA OldTextColor = TextRender()->GetTextColor();
	TextRender()->TextColor(ColorRGBA(0.0f, 0.0f, 0.0f, 0.0f));
	if(m_SelectionCalcContainerIndex.Valid())
		TextRender()->RecreateTextContainerSoft(m_SelectionCalcContainerIndex, &Cursor, pText, Length);
	else
		TextRender()->CreateTextContainer(m_SelectionCalcContainerIndex, &Cursor, pText, Length);
	TextRender()->TextColor(OldTextColor);

	if(Cursor.m_SelectionStart < 0 || Cursor.m_SelectionEnd < 0)
		return false;

	RangeStart = std::min(Cursor.m_SelectionStart, Cursor.m_SelectionEnd);
	RangeEnd = std::max(Cursor.m_SelectionStart, Cursor.m_SelectionEnd);
	return RangeStart < RangeEnd;
}

void CChat::UpdateLineSelection(CLine &Line, int StartChar, int EndChar, vec2 TextPos, float LineWidth, float RealMsgPaddingTee, bool IsScoreBoardOpen) const
{
	if(StartChar < 0 || EndChar <= StartChar)
	{
		StartChar = -1;
		EndChar = -1;
	}

	if(Line.m_SelectionStartChar == StartChar && Line.m_SelectionEndChar == EndChar)
		return;

	ClearLineSelection(Line);
	Line.m_SelectionStartChar = StartChar;
	Line.m_SelectionEndChar = EndChar;
	if(StartChar < 0)
		return;

	char aPrefix[128];
	char aFullText[MAX_CHAT_LENGTH + 256];
	LinePrefixText(Line, aPrefix, sizeof(aPrefix));
	LineSelectionText(Line, aFullText, sizeof(aFullText));
	const size_t PrefixBytes = str_length(aPrefix);
	const int PrefixChars = (int)str_utf8_offset_bytes_to_chars(aPrefix, PrefixBytes);
	const int TotalChars = (int)str_utf8_offset_bytes_to_chars(aFullText, str_length(aFullText));

	StartChar = std::clamp(StartChar, 0, TotalChars);
	EndChar = std::clamp(EndChar, StartChar, TotalChars);
	if(StartChar == EndChar)
	{
		Line.m_SelectionStartChar = -1;
		Line.m_SelectionEndChar = -1;
		return;
	}

	CTextCursor PrefixCursor, BodyCursor;
	PrepareSelectionCursors(Line, TextPos, LineWidth, RealMsgPaddingTee, IsScoreBoardOpen, PrefixCursor, BodyCursor);

	const ColorRGBA OldTextColor = TextRender()->GetTextColor();
	const unsigned OldRenderFlags = TextRender()->GetRenderFlags();
	TextRender()->TextColor(ColorRGBA(0.0f, 0.0f, 0.0f, 0.0f));
	TextRender()->SetRenderFlags(OldRenderFlags | ETextRenderFlags::TEXT_RENDER_FLAG_NO_AUTOMATIC_QUAD_UPLOAD);

	const int PrefixStart = std::clamp(StartChar, 0, PrefixChars);
	const int PrefixEnd = std::clamp(EndChar, 0, PrefixChars);
	if(PrefixStart < PrefixEnd)
	{
		PrefixCursor.m_CalculateSelectionMode = TEXT_CURSOR_SELECTION_MODE_SET;
		PrefixCursor.m_SelectionStart = PrefixStart;
		PrefixCursor.m_SelectionEnd = PrefixEnd;
		TextRender()->CreateTextContainer(Line.m_PrefixSelectionContainerIndex, &PrefixCursor, aFullText, (int)PrefixBytes);
	}

	const int BodyStart = std::clamp(StartChar - PrefixChars, 0, TotalChars - PrefixChars);
	const int BodyEnd = std::clamp(EndChar - PrefixChars, 0, TotalChars - PrefixChars);
	if(BodyStart < BodyEnd)
	{
		BodyCursor.m_CalculateSelectionMode = TEXT_CURSOR_SELECTION_MODE_SET;
		BodyCursor.m_SelectionStart = BodyStart;
		BodyCursor.m_SelectionEnd = BodyEnd;
		TextRender()->CreateTextContainer(Line.m_BodySelectionContainerIndex, &BodyCursor, aFullText + PrefixBytes);
	}

	TextRender()->SetRenderFlags(OldRenderFlags);
	TextRender()->TextColor(OldTextColor);
}

void CChat::OnWindowResize()
{
	RebuildChat();
}

void CChat::OnShutdown()
{
	TextRender()->DeleteTextContainer(m_SelectionCalcContainerIndex);
}

void CChat::Reset()
{
	ClearLines();

	m_Show = false;
	m_CompletionUsed = false;
	m_CompletionChosen = -1;
	m_aCompletionBuffer[0] = 0;
	m_PlaceholderOffset = 0;
	m_PlaceholderLength = 0;
	m_pHistoryEntry = nullptr;
	m_PendingChatCounter = 0;
	m_LastChatSend = 0;
	m_CurrentLine = 0;
	m_IsInputCensored = false;
	m_EditingNewLine = true;
	m_ServerSupportsCommandInfo = false;
	m_ServerCommandsNeedSorting = false;
	m_aCurrentInputText[0] = '\0';
	DisableMode();
	m_vServerCommands.clear();
	std::fill(std::begin(m_aLastSoundPlayed), std::end(m_aLastSoundPlayed), 0);
}

void CChat::OnRelease()
{
	m_Show = false;
}

void CChat::OnStateChange(int NewState, int OldState)
{
	if(OldState <= IClient::STATE_CONNECTING)
		Reset();
}

void CChat::ConSay(IConsole::IResult *pResult, void *pUserData)
{
	((CChat *)pUserData)->SendChat(0, pResult->GetString(0));
}

void CChat::ConSayTeam(IConsole::IResult *pResult, void *pUserData)
{
	((CChat *)pUserData)->SendChat(1, pResult->GetString(0));
}

void CChat::ConChat(IConsole::IResult *pResult, void *pUserData)
{
	const char *pMode = pResult->GetString(0);
	if(str_comp(pMode, "all") == 0)
		((CChat *)pUserData)->EnableMode(0);
	else if(str_comp(pMode, "team") == 0)
		((CChat *)pUserData)->EnableMode(1);
	else
		log_error("chat", "expected all or team as mode");

	if(pResult->GetString(1)[0] || g_Config.m_ClChatReset)
		((CChat *)pUserData)->m_Input.Set(pResult->GetString(1));
}

void CChat::ConShowChat(IConsole::IResult *pResult, void *pUserData)
{
	((CChat *)pUserData)->m_Show = pResult->GetInteger(0) != 0;
}

void CChat::ConToggleChatCursor(IConsole::IResult *pResult, void *pUserData)
{
	CChat *pSelf = static_cast<CChat *>(pUserData);
	if(!pSelf->IsActive() ||
		pSelf->GameClient()->m_Menus.IsActive() ||
		pSelf->Client()->State() == IClient::STATE_DEMOPLAYBACK)
		return;

	if(pSelf->GameClient()->m_Scoreboard.IsMouseUnlocked())
		pSelf->HideMouseForChat();
	else
		pSelf->ShowMouseForChat();
}

void CChat::ShowMouseForChat()
{
	if(!IsActive() ||
		GameClient()->m_Menus.IsActive() ||
		Client()->State() == IClient::STATE_DEMOPLAYBACK)
		return;

	CScoreboard &Scoreboard = GameClient()->m_Scoreboard;
	Scoreboard.UnlockMouse();
}

void CChat::HideMouseForChat()
{
	CScoreboard &Scoreboard = GameClient()->m_Scoreboard;
	if(Scoreboard.IsMouseUnlocked() && !Scoreboard.IsActive())
		Scoreboard.LockMouse();
}

void CChat::ConEcho(IConsole::IResult *pResult, void *pUserData)
{
	((CChat *)pUserData)->Echo(pResult->GetString(0));
}

void CChat::ConEchoConfig(IConsole::IResult *pResult, void *pUserData)
{
	((CChat *)pUserData)->EchoConfig(pResult->GetString(0));
}

void CChat::ConClearChat(IConsole::IResult *pResult, void *pUserData)
{
	((CChat *)pUserData)->ClearLines();
}

void CChat::ConchainChatOld(IConsole::IResult *pResult, void *pUserData, IConsole::FCommandCallback pfnCallback, void *pCallbackUserData)
{
	pfnCallback(pResult, pCallbackUserData);
	((CChat *)pUserData)->RebuildChat();
}

void CChat::ConchainChatFontSize(IConsole::IResult *pResult, void *pUserData, IConsole::FCommandCallback pfnCallback, void *pCallbackUserData)
{
	pfnCallback(pResult, pCallbackUserData);
	CChat *pChat = (CChat *)pUserData;
	pChat->EnsureCoherentWidth();
	pChat->RebuildChat();
}

void CChat::ConchainChatWidth(IConsole::IResult *pResult, void *pUserData, IConsole::FCommandCallback pfnCallback, void *pCallbackUserData)
{
	pfnCallback(pResult, pCallbackUserData);
	CChat *pChat = (CChat *)pUserData;
	pChat->EnsureCoherentFontSize();
	pChat->RebuildChat();
}

void CChat::Echo(const char *pString)
{
	AddLine(CLIENT_MSG, 0, pString);
}

void CChat::EchoConfig(const char *pName)
{
	char aBuf[2048];
	const SConfigVariable *pVariable = GameClient()->ConfigManager()->FindVariable(pName);
	if(pVariable == nullptr)
	{
		str_format(aBuf, sizeof(aBuf), "Invalid config variable: %s", pName);
	}
	else
	{
		pVariable->SerializeHumanReadable(aBuf, sizeof(aBuf));
	}
	Echo(aBuf);
}

void CChat::OnConsoleInit()
{
	Console()->Register("say", "r[message]", CFGFLAG_CLIENT, ConSay, this, "Say in chat");
	Console()->Register("say_team", "r[message]", CFGFLAG_CLIENT, ConSayTeam, this, "Say in team chat");
	Console()->Register("chat", "s['team'|'all'] ?r[message]", CFGFLAG_CLIENT, ConChat, this, "Enable chat with all/team mode");
	Console()->Register("+show_chat", "", CFGFLAG_CLIENT, ConShowChat, this, "Show chat");
	Console()->Register("echo", "r[message]", CFGFLAG_CLIENT | CFGFLAG_STORE, ConEcho, this, "Echo the text in chat window");
	Console()->Register("echo_config", "r[config]", CFGFLAG_CLIENT | CFGFLAG_STORE, ConEchoConfig, this, "Echo the config value in chat window");
	Console()->Register("clear_chat", "", CFGFLAG_CLIENT | CFGFLAG_STORE, ConClearChat, this, "Clear chat messages");
	Console()->Register("toggle_chat_cursor", "", CFGFLAG_CLIENT, ConToggleChatCursor, this, "Toggle chat cursor");
}

void CChat::OnInit()
{
	Reset();
	Console()->Chain("cl_chat_old", ConchainChatOld, this);
	Console()->Chain("cl_chat_size", ConchainChatFontSize, this);
	Console()->Chain("cl_chat_width", ConchainChatWidth, this);
}

bool CChat::OnInput(const IInput::CEvent &Event)
{
	if(m_Mode == MODE_NONE)
		return false;

	if(Event.m_Key == KEY_MOUSE_1)
	{
		if(Event.m_Flags & IInput::FLAG_PRESS && GameClient()->m_Scoreboard.IsMouseUnlocked())
		{
			ResetSelection();
			m_Selecting = true;
			m_SelectionPress = ChatMousePos();
			m_SelectionRelease = m_SelectionPress;
			return true;
		}
		if(Event.m_Flags & IInput::FLAG_RELEASE)
		{
			if(m_Selecting)
			{
				m_Selecting = false;
				m_SelectionJustReleased = true;
				m_SelectionRelease = ChatMousePos();
			}
			if(GameClient()->m_Scoreboard.IsMouseUnlocked())
				return true;
		}
	}

	if(Event.m_Flags & IInput::FLAG_PRESS)
	{
		if(Event.m_Key == KEY_MOUSE_WHEEL_UP)
		{
			m_ScrollOffset = std::min(m_ScrollOffset + 3, std::max(0, m_NumLines - 1));
			return true;
		}
		if(Event.m_Key == KEY_MOUSE_WHEEL_DOWN)
		{
			m_ScrollOffset = std::max(m_ScrollOffset - 3, 0);
			return true;
		}
	}

	if(Event.m_Flags & IInput::FLAG_PRESS && Event.m_Key == KEY_ESCAPE)
	{
		if(GameClient()->m_Scoreboard.IsMouseUnlocked() && !GameClient()->m_Scoreboard.IsActive())
		{
			HideMouseForChat();
			return true;
		}

		DisableMode();
		GameClient()->OnRelease();
		if(g_Config.m_ClChatReset)
		{
			m_Input.Clear();
			m_pHistoryEntry = nullptr;
			m_EditingNewLine = true;
		}
	}
	else if(Event.m_Flags & IInput::FLAG_PRESS && (Event.m_Key == KEY_RETURN || Event.m_Key == KEY_KP_ENTER))
	{
		if(m_ServerCommandsNeedSorting)
		{
			std::sort(m_vServerCommands.begin(), m_vServerCommands.end());
			m_ServerCommandsNeedSorting = false;
		}

		SendChatQueued(m_Input.GetString());
		m_pHistoryEntry = nullptr;
		m_EditingNewLine = true;
		DisableMode();
		GameClient()->OnRelease();
		m_Input.Clear();
	}
	if(Event.m_Flags & IInput::FLAG_PRESS && Input()->ModifierIsPressed() && Event.m_Key == KEY_C && !m_Input.HasSelection())
	{
		std::string SelectionText;
		for(const CSelectionRange &Range : m_vSelectionRanges)
		{
			if(Range.m_Text.empty() || Range.m_LineId < m_NextLineId - m_NumLines + 1 || Range.m_LineId > m_NextLineId)
				continue;

			const int LineOffset = (int)(m_NextLineId - Range.m_LineId);
			const CLine &Line = m_aLines[(m_CurrentLine - LineOffset + MAX_LINES) % MAX_LINES];
			if(!Line.m_Initialized || Line.m_Id != Range.m_LineId)
				continue;

			if(!SelectionText.empty())
				SelectionText += '\n';
			SelectionText += Range.m_Text;
		}
		if(!SelectionText.empty())
			Input()->SetClipboardText(SelectionText.c_str());
		return true;
	}
	if(Event.m_Flags & IInput::FLAG_PRESS && Event.m_Key == KEY_TAB)
	{
		const bool ShiftPressed = Input()->ShiftIsPressed();

		// fill the completion buffer
		if(!m_CompletionUsed)
		{
			const char *pCursor = m_Input.GetString() + m_Input.GetCursorOffset();
			for(size_t Count = 0; Count < m_Input.GetCursorOffset() && *(pCursor - 1) != ' '; --pCursor, ++Count)
				;
			m_PlaceholderOffset = pCursor - m_Input.GetString();

			for(m_PlaceholderLength = 0; *pCursor && *pCursor != ' '; ++pCursor)
				++m_PlaceholderLength;

			str_truncate(m_aCompletionBuffer, sizeof(m_aCompletionBuffer), m_Input.GetString() + m_PlaceholderOffset, m_PlaceholderLength);
		}

		if(!m_CompletionUsed && m_aCompletionBuffer[0] != '/')
		{
			// Create the completion list of player names through which the player can iterate
			const char *PlayerName, *FoundInput;
			m_PlayerCompletionListLength = 0;
			for(auto &PlayerInfo : GameClient()->m_Snap.m_apInfoByName)
			{
				if(PlayerInfo)
				{
					PlayerName = GameClient()->m_aClients[PlayerInfo->m_ClientId].m_aName;
					FoundInput = str_utf8_find_nocase(PlayerName, m_aCompletionBuffer);
					if(FoundInput != nullptr)
					{
						m_aPlayerCompletionList[m_PlayerCompletionListLength].m_ClientId = PlayerInfo->m_ClientId;
						// The score for suggesting a player name is determined by the distance of the search input to the beginning of the player name
						m_aPlayerCompletionList[m_PlayerCompletionListLength].m_Score = (int)(FoundInput - PlayerName);
						m_PlayerCompletionListLength++;
					}
				}
			}
			std::stable_sort(m_aPlayerCompletionList, m_aPlayerCompletionList + m_PlayerCompletionListLength,
				[](const CRateablePlayer &Player1, const CRateablePlayer &Player2) -> bool {
					return Player1.m_Score < Player2.m_Score;
				});
		}

		if(m_aCompletionBuffer[0] == '/' && !m_vServerCommands.empty())
		{
			CCommand *pCompletionCommand = nullptr;

			const size_t NumCommands = m_vServerCommands.size();

			if(ShiftPressed && m_CompletionUsed)
				m_CompletionChosen--;
			else if(!ShiftPressed)
				m_CompletionChosen++;
			m_CompletionChosen = (m_CompletionChosen + 2 * NumCommands) % (2 * NumCommands);

			m_CompletionUsed = true;

			const char *pCommandStart = m_aCompletionBuffer + 1;
			for(size_t i = 0; i < 2 * NumCommands; ++i)
			{
				int SearchType;
				int Index;

				if(ShiftPressed)
				{
					SearchType = ((m_CompletionChosen - i + 2 * NumCommands) % (2 * NumCommands)) / NumCommands;
					Index = (m_CompletionChosen - i + NumCommands) % NumCommands;
				}
				else
				{
					SearchType = ((m_CompletionChosen + i) % (2 * NumCommands)) / NumCommands;
					Index = (m_CompletionChosen + i) % NumCommands;
				}

				auto &Command = m_vServerCommands[Index];

				if(str_startswith_nocase(Command.m_aName, pCommandStart))
				{
					pCompletionCommand = &Command;
					m_CompletionChosen = Index + SearchType * NumCommands;
					break;
				}
			}

			// insert the command
			if(pCompletionCommand)
			{
				char aBuf[MAX_CHAT_LENGTH];
				// add part before the name
				str_truncate(aBuf, sizeof(aBuf), m_Input.GetString(), m_PlaceholderOffset);

				// add the command
				str_append(aBuf, "/");
				str_append(aBuf, pCompletionCommand->m_aName);

				// add separator
				const char *pSeparator = pCompletionCommand->m_aParams[0] == '\0' ? "" : " ";
				str_append(aBuf, pSeparator);

				// add part after the name
				str_append(aBuf, m_Input.GetString() + m_PlaceholderOffset + m_PlaceholderLength);

				m_PlaceholderLength = str_length(pSeparator) + str_length(pCompletionCommand->m_aName) + 1;
				m_Input.Set(aBuf);
				m_Input.SetCursorOffset(m_PlaceholderOffset + m_PlaceholderLength);
			}
		}
		else
		{
			// find next possible name
			const char *pCompletionString = nullptr;
			if(m_PlayerCompletionListLength > 0)
			{
				// We do this in a loop, if a player left the game during the repeated pressing of Tab, they are skipped
				CGameClient::CClientData *pCompletionClientData;
				for(int i = 0; i < m_PlayerCompletionListLength; ++i)
				{
					if(ShiftPressed && m_CompletionUsed)
					{
						m_CompletionChosen--;
					}
					else if(!ShiftPressed)
					{
						m_CompletionChosen++;
					}
					if(m_CompletionChosen < 0)
					{
						m_CompletionChosen += m_PlayerCompletionListLength;
					}
					m_CompletionChosen %= m_PlayerCompletionListLength;
					m_CompletionUsed = true;

					pCompletionClientData = &GameClient()->m_aClients[m_aPlayerCompletionList[m_CompletionChosen].m_ClientId];
					if(!pCompletionClientData->m_Active)
					{
						continue;
					}

					pCompletionString = pCompletionClientData->m_aName;
					break;
				}
			}

			// insert the name
			if(pCompletionString)
			{
				char aBuf[MAX_CHAT_LENGTH];
				// add part before the name
				str_truncate(aBuf, sizeof(aBuf), m_Input.GetString(), m_PlaceholderOffset);

				// quote the name
				char aQuoted[128];
				if(m_Input.GetString()[0] == '/' && (str_find(pCompletionString, " ") || str_find(pCompletionString, "\"")))
				{
					// escape the name
					str_copy(aQuoted, "\"");
					char *pDst = aQuoted + str_length(aQuoted);
					str_escape(&pDst, pCompletionString, aQuoted + sizeof(aQuoted));
					str_append(aQuoted, "\"");

					pCompletionString = aQuoted;
				}

				// add the name
				str_append(aBuf, pCompletionString);

				// add separator
				const char *pSeparator = "";
				if(*(m_Input.GetString() + m_PlaceholderOffset + m_PlaceholderLength) != ' ')
					pSeparator = m_PlaceholderOffset == 0 ? ": " : " ";
				else if(m_PlaceholderOffset == 0)
					pSeparator = ":";
				if(*pSeparator)
					str_append(aBuf, pSeparator);

				// add part after the name
				str_append(aBuf, m_Input.GetString() + m_PlaceholderOffset + m_PlaceholderLength);

				m_PlaceholderLength = str_length(pSeparator) + str_length(pCompletionString);
				m_Input.Set(aBuf);
				m_Input.SetCursorOffset(m_PlaceholderOffset + m_PlaceholderLength);
			}
		}
	}
	else
	{
		// reset name completion process
		if(Event.m_Flags & IInput::FLAG_PRESS && Event.m_Key != KEY_TAB && Event.m_Key != KEY_LSHIFT && Event.m_Key != KEY_RSHIFT)
		{
			m_CompletionChosen = -1;
			m_CompletionUsed = false;
		}

		m_Input.ProcessInput(Event);
	}

	if(Event.m_Flags & IInput::FLAG_PRESS && Event.m_Key == KEY_UP)
	{
		if(m_EditingNewLine)
		{
			str_copy(m_aCurrentInputText, m_Input.GetString());
			m_EditingNewLine = false;
		}

		if(m_pHistoryEntry)
		{
			CHistoryEntry *pTest = m_History.Prev(m_pHistoryEntry);

			if(pTest)
				m_pHistoryEntry = pTest;
		}
		else
		{
			m_pHistoryEntry = m_History.Last();
		}

		if(m_pHistoryEntry)
			m_Input.Set(m_pHistoryEntry->m_aText);
	}
	else if(Event.m_Flags & IInput::FLAG_PRESS && Event.m_Key == KEY_DOWN)
	{
		if(m_pHistoryEntry)
			m_pHistoryEntry = m_History.Next(m_pHistoryEntry);

		if(m_pHistoryEntry)
		{
			m_Input.Set(m_pHistoryEntry->m_aText);
		}
		else if(!m_EditingNewLine)
		{
			m_Input.Set(m_aCurrentInputText);
			m_EditingNewLine = true;
		}
	}

	return true;
}

void CChat::EnableMode(int Team)
{
	if(Client()->State() == IClient::STATE_DEMOPLAYBACK)
		return;

	if(m_Mode == MODE_NONE)
	{
		if(Team)
			m_Mode = MODE_TEAM;
		else
			m_Mode = MODE_ALL;

		m_CompletionChosen = -1;
		m_CompletionUsed = false;
		m_Input.Activate(EInputPriority::CHAT);
	}
}

void CChat::DisableMode()
{
	if(m_Mode != MODE_NONE)
	{
		m_Mode = MODE_NONE;
		m_ScrollOffset = 0;
		ResetSelection();
		m_Input.Deactivate();
	}
}

void CChat::OnMessage(int MsgType, void *pRawMsg)
{
	if(GameClient()->m_SuppressEvents)
		return;

	if(MsgType == NETMSGTYPE_SV_CHAT)
	{
		CNetMsg_Sv_Chat *pMsg = (CNetMsg_Sv_Chat *)pRawMsg;

		/*
		if(g_Config.m_ClCensorChat)
		{
			char aMessage[MAX_CHAT_LENGTH];
			str_copy(aMessage, pMsg->m_pMessage);
			GameClient()->m_Censor.CensorMessage(aMessage);
			AddLine(pMsg->m_ClientId, pMsg->m_Team, aMessage);
		}
		else
			AddLine(pMsg->m_ClientId, pMsg->m_Team, pMsg->m_pMessage);
		*/

		AddLine(pMsg->m_ClientId, pMsg->m_Team, pMsg->m_pMessage);

		if(Client()->State() != IClient::STATE_DEMOPLAYBACK &&
			pMsg->m_ClientId == SERVER_MSG)
		{
			StoreSave(pMsg->m_pMessage);
		}
	}
	else if(MsgType == NETMSGTYPE_SV_COMMANDINFO)
	{
		CNetMsg_Sv_CommandInfo *pMsg = (CNetMsg_Sv_CommandInfo *)pRawMsg;
		if(!m_ServerSupportsCommandInfo)
		{
			m_vServerCommands.clear();
			m_ServerSupportsCommandInfo = true;
		}
		RegisterCommand(pMsg->m_pName, pMsg->m_pArgsFormat, pMsg->m_pHelpText);
	}
	else if(MsgType == NETMSGTYPE_SV_COMMANDINFOREMOVE)
	{
		CNetMsg_Sv_CommandInfoRemove *pMsg = (CNetMsg_Sv_CommandInfoRemove *)pRawMsg;
		UnregisterCommand(pMsg->m_pName);
	}
}

bool CChat::LineShouldHighlight(const char *pLine, const char *pName)
{
	const char *pHit = str_utf8_find_nocase(pLine, pName);

	while(pHit)
	{
		int Length = str_length(pName);

		if(Length > 0 && (pLine == pHit || pHit[-1] == ' ') && (pHit[Length] == 0 || pHit[Length] == ' ' || pHit[Length] == '.' || pHit[Length] == '!' || pHit[Length] == ',' || pHit[Length] == '?' || pHit[Length] == ':'))
			return true;

		pHit = str_utf8_find_nocase(pHit + 1, pName);
	}

	return false;
}

static constexpr const char *SAVES_HEADER[] = {
	"Time",
	"Player",
	"Map",
	"Code",
};

// TODO: remove this in a few releases (in 2027 or later)
//       it got deprecated by CGameClient::StoreSave
void CChat::StoreSave(const char *pText)
{
	const char *pStart = str_find(pText, "Team successfully saved by ");
	const char *pMid = str_find(pText, ". Use '/load ");
	const char *pOn = str_find(pText, "' on ");
	const char *pEnd = str_find(pText, pOn ? " to continue" : "' to continue");

	if(!pStart || !pMid || !pEnd || pMid < pStart || pEnd < pMid || (pOn && (pOn < pMid || pEnd < pOn)))
		return;

	char aName[16];
	str_truncate(aName, sizeof(aName), pStart + 27, pMid - pStart - 27);

	char aSaveCode[64];

	str_truncate(aSaveCode, sizeof(aSaveCode), pMid + 13, (pOn ? pOn : pEnd) - pMid - 13);

	char aTimestamp[20];
	str_timestamp_format(aTimestamp, sizeof(aTimestamp), TimestampFormat::SPACE);

	const bool SavesFileExists = Storage()->FileExists(SAVES_FILE, IStorage::TYPE_SAVE);
	IOHANDLE File = Storage()->OpenFile(SAVES_FILE, IOFLAG_APPEND, IStorage::TYPE_SAVE);
	if(!File)
		return;

	const char *apColumns[4] = {
		aTimestamp,
		aName,
		GameClient()->Map()->BaseName(),
		aSaveCode,
	};

	if(!SavesFileExists)
	{
		CsvWrite(File, 4, SAVES_HEADER);
	}
	CsvWrite(File, 4, apColumns);
	io_close(File);
}

void CChat::AddLine(int ClientId, int Team, const char *pLine)
{
	if(*pLine == 0 ||
		(ClientId == SERVER_MSG && !g_Config.m_ClShowChatSystem) ||
		(ClientId >= 0 && (GameClient()->m_aClients[ClientId].m_aName[0] == '\0' || // unknown client
					  GameClient()->m_aClients[ClientId].m_ChatIgnore ||
					  (GameClient()->m_Snap.m_LocalClientId != ClientId && g_Config.m_ClShowChatFriends && !GameClient()->m_aClients[ClientId].m_Friend) ||
					  (GameClient()->m_Snap.m_LocalClientId != ClientId && g_Config.m_ClShowChatTeamMembersOnly && GameClient()->IsOtherTeam(ClientId) && GameClient()->m_Teams.Team(GameClient()->m_Snap.m_LocalClientId) != TEAM_FLOCK) ||
					  (GameClient()->m_Snap.m_LocalClientId != ClientId && GameClient()->m_aClients[ClientId].m_Foe))))
		return;

	// trim right and set maximum length to 256 utf8-characters
	int Length = 0;
	const char *pStr = pLine;
	const char *pEnd = nullptr;
	while(*pStr)
	{
		const char *pStrOld = pStr;
		int Code = str_utf8_decode(&pStr);

		// check if unicode is not empty
		if(!str_utf8_isspace(Code))
		{
			pEnd = nullptr;
		}
		else if(pEnd == nullptr)
		{
			pEnd = pStrOld;
		}

		if(++Length >= MAX_CHAT_LENGTH)
		{
			*(const_cast<char *>(pStr)) = '\0';
			break;
		}
	}
	if(pEnd != nullptr)
		*(const_cast<char *>(pEnd)) = '\0';

	if(*pLine == 0)
		return;

	bool Highlighted = false;

	auto &&FChatMsgCheckAndPrint = [](const CLine &Line) {
		ColorRGBA ChatLogColor = ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f);
		if(Line.m_Highlighted)
		{
			ChatLogColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClMessageHighlightColor));
		}
		else
		{
			if(Line.m_Friend && g_Config.m_ClMessageFriend)
				ChatLogColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClMessageFriendColor));
			else if(Line.m_Team)
				ChatLogColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClMessageTeamColor));
			else if(Line.m_ClientId == SERVER_MSG)
				ChatLogColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClMessageSystemColor));
			else if(Line.m_ClientId == CLIENT_MSG)
				ChatLogColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClMessageClientColor));
			else // regular message
				ChatLogColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClMessageColor));
		}

		const char *pFrom;
		if(Line.m_Whisper)
			pFrom = "chat/whisper";
		else if(Line.m_Team)
			pFrom = "chat/team";
		else if(Line.m_ClientId == SERVER_MSG)
			pFrom = "chat/server";
		else if(Line.m_ClientId == CLIENT_MSG)
			pFrom = "chat/client";
		else
			pFrom = "chat/all";

		log_info_color(color_cast<LOG_COLOR>(ChatLogColor), pFrom, "%s%s%s", Line.m_aName, Line.m_ClientId >= 0 ? ": " : "", Line.m_aText);
	};

	// Custom color for new line
	std::optional<ColorRGBA> CustomColor = std::nullopt;
	if(ClientId == CLIENT_MSG)
		CustomColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClMessageClientColor));

	CLine &PreviousLine = m_aLines[m_CurrentLine];

	// Team Number:
	// 0 = global; 1 = team; 2 = sending whisper; 3 = receiving whisper

	// If it's a client message, m_aText will have ": " prepended so we have to work around it.
	if(PreviousLine.m_Initialized &&
		PreviousLine.m_TeamNumber == Team &&
		PreviousLine.m_ClientId == ClientId &&
		str_comp(PreviousLine.m_aText, pLine) == 0 &&
		PreviousLine.m_CustomColor == CustomColor)
	{
		char aOldPrefix[128];
		LinePrefixText(PreviousLine, aOldPrefix, sizeof(aOldPrefix));

		PreviousLine.m_TimesRepeated++;
		TextRender()->DeleteTextContainer(PreviousLine.m_TextContainerIndex);
		Graphics()->DeleteQuadContainer(PreviousLine.m_QuadContainerIndex);
		ClearLineSelection(PreviousLine);
		PreviousLine.m_Time = time();
		PreviousLine.m_aYOffset[0] = -1.0f;
		PreviousLine.m_aYOffset[1] = -1.0f;

		if(!m_vSelectionRanges.empty())
		{
			char aNewPrefix[128];
			LinePrefixText(PreviousLine, aNewPrefix, sizeof(aNewPrefix));
			const size_t OldPrefixBytes = str_length(aOldPrefix);
			const size_t NewPrefixBytes = str_length(aNewPrefix);
			const int PrefixCharDelta = (int)str_utf8_offset_bytes_to_chars(aNewPrefix, NewPrefixBytes) - (int)str_utf8_offset_bytes_to_chars(aOldPrefix, OldPrefixBytes);

			size_t CommonBytes = 0;
			const size_t MinPrefixBytes = std::min(OldPrefixBytes, NewPrefixBytes);
			while(CommonBytes < MinPrefixBytes && aOldPrefix[CommonBytes] == aNewPrefix[CommonBytes])
				++CommonBytes;
			const int ChangeChar = (int)str_utf8_offset_bytes_to_chars(aOldPrefix, CommonBytes);

			char aNewText[MAX_CHAT_LENGTH + 256];
			LineSelectionText(PreviousLine, aNewText, sizeof(aNewText));
			const int TotalChars = (int)str_utf8_offset_bytes_to_chars(aNewText, str_length(aNewText));

			const auto ShiftChar = [ChangeChar, PrefixCharDelta](int CharIndex) {
				return CharIndex <= ChangeChar ? CharIndex : std::max(ChangeChar, CharIndex + PrefixCharDelta);
			};

			for(auto It = m_vSelectionRanges.begin(); It != m_vSelectionRanges.end();)
			{
				if(It->m_LineId != PreviousLine.m_Id)
				{
					++It;
					continue;
				}

				const int StartChar = std::clamp(ShiftChar(It->m_StartChar), 0, TotalChars);
				const int EndChar = std::clamp(ShiftChar(It->m_EndChar), StartChar, TotalChars);
				if(StartChar == EndChar)
				{
					It = m_vSelectionRanges.erase(It);
					continue;
				}

				It->m_StartChar = StartChar;
				It->m_EndChar = EndChar;
				const size_t ByteStart = str_utf8_offset_chars_to_bytes(aNewText, StartChar);
				const size_t ByteEnd = str_utf8_offset_chars_to_bytes(aNewText, EndChar);
				It->m_Text.assign(aNewText + ByteStart, ByteEnd - ByteStart);
				++It;
			}
		}

		FChatMsgCheckAndPrint(PreviousLine);
		return;
	}

	if(m_ScrollOffset > 0)
		++m_ScrollOffset;

	m_CurrentLine = (m_CurrentLine + 1) % MAX_LINES;
	m_NumLines = std::min(m_NumLines + 1, (int)MAX_LINES);
	m_ScrollOffset = std::min(m_ScrollOffset, m_NumLines - 1);

	CLine &CurrentLine = m_aLines[m_CurrentLine];
	CurrentLine.Reset(*this);
	CurrentLine.m_Initialized = true;
	CurrentLine.m_Id = ++m_NextLineId;
	CurrentLine.m_Time = time();
	CurrentLine.m_aYOffset[0] = -1.0f;
	CurrentLine.m_aYOffset[1] = -1.0f;
	CurrentLine.m_ClientId = ClientId;
	CurrentLine.m_TeamNumber = Team;
	CurrentLine.m_Team = Team == 1;
	CurrentLine.m_Whisper = Team >= 2;
	CurrentLine.m_NameColor = -2;
	CurrentLine.m_CustomColor = CustomColor;

	// check for highlighted name
	if(Client()->State() != IClient::STATE_DEMOPLAYBACK)
	{
		if(ClientId >= 0 && ClientId != GameClient()->m_aLocalIds[0] && ClientId != GameClient()->m_aLocalIds[1])
		{
			for(int LocalId : GameClient()->m_aLocalIds)
			{
				Highlighted |= LocalId >= 0 && LineShouldHighlight(pLine, GameClient()->m_aClients[LocalId].m_aName);
			}
		}
	}
	else
	{
		// on demo playback use local id from snap directly,
		// since m_aLocalIds isn't valid there
		Highlighted |= GameClient()->m_Snap.m_LocalClientId >= 0 && LineShouldHighlight(pLine, GameClient()->m_aClients[GameClient()->m_Snap.m_LocalClientId].m_aName);
	}
	CurrentLine.m_Highlighted = Highlighted;

	str_copy(CurrentLine.m_aText, pLine);

	if(CurrentLine.m_ClientId == SERVER_MSG)
	{
		str_copy(CurrentLine.m_aName, "*** ");
	}
	else if(CurrentLine.m_ClientId == CLIENT_MSG)
	{
		str_copy(CurrentLine.m_aName, "— ");
	}
	else
	{
		const auto &LineAuthor = GameClient()->m_aClients[CurrentLine.m_ClientId];

		if(LineAuthor.m_Active)
		{
			if(LineAuthor.m_Team == TEAM_SPECTATORS)
				CurrentLine.m_NameColor = TEAM_SPECTATORS;

			if(GameClient()->IsTeamPlay())
			{
				if(LineAuthor.m_Team == TEAM_RED)
					CurrentLine.m_NameColor = TEAM_RED;
				else if(LineAuthor.m_Team == TEAM_BLUE)
					CurrentLine.m_NameColor = TEAM_BLUE;
			}
		}

		if(Team == TEAM_WHISPER_SEND)
		{
			str_copy(CurrentLine.m_aName, "→");
			if(LineAuthor.m_Active)
			{
				str_append(CurrentLine.m_aName, " ");
				str_append(CurrentLine.m_aName, LineAuthor.m_aName);
			}
			CurrentLine.m_NameColor = TEAM_BLUE;
			CurrentLine.m_Highlighted = false;
			Highlighted = false;
		}
		else if(Team == TEAM_WHISPER_RECV)
		{
			str_copy(CurrentLine.m_aName, "←");
			if(LineAuthor.m_Active)
			{
				str_append(CurrentLine.m_aName, " ");
				str_append(CurrentLine.m_aName, LineAuthor.m_aName);
			}
			CurrentLine.m_NameColor = TEAM_RED;
			CurrentLine.m_Highlighted = true;
			Highlighted = true;
		}
		else
		{
			str_copy(CurrentLine.m_aName, LineAuthor.m_aName);
		}

		if(LineAuthor.m_Active)
		{
			CurrentLine.m_Friend = LineAuthor.m_Friend;
			CurrentLine.m_pManagedTeeRenderInfo = GameClient()->CreateManagedTeeRenderInfo(LineAuthor);
		}
	}

	FChatMsgCheckAndPrint(CurrentLine);

	// play sound
	int64_t Now = time();
	if(ClientId == SERVER_MSG)
	{
		if(Now - m_aLastSoundPlayed[CHAT_SERVER] >= time_freq() * 3 / 10)
		{
			if(g_Config.m_SndServerMessage)
			{
				GameClient()->m_Sounds.Play(CSounds::CHN_GUI, SOUND_CHAT_SERVER, 1.0f);
				m_aLastSoundPlayed[CHAT_SERVER] = Now;
			}
		}
	}
	else if(ClientId == CLIENT_MSG)
	{
		// No sound yet
	}
	else if(Highlighted && Client()->State() != IClient::STATE_DEMOPLAYBACK)
	{
		if(Now - m_aLastSoundPlayed[CHAT_HIGHLIGHT] >= time_freq() * 3 / 10)
		{
			char aBuf[1024];
			str_format(aBuf, sizeof(aBuf), "%s: %s", CurrentLine.m_aName, CurrentLine.m_aText);
			Client()->Notify("DDNet Chat", aBuf);
			if(g_Config.m_SndHighlight)
			{
				GameClient()->m_Sounds.Play(CSounds::CHN_GUI, SOUND_CHAT_HIGHLIGHT, 1.0f);
				m_aLastSoundPlayed[CHAT_HIGHLIGHT] = Now;
			}

			if(g_Config.m_ClEditor)
			{
				GameClient()->Editor()->UpdateMentions();
			}
		}
	}
	else if(Team != TEAM_WHISPER_SEND)
	{
		if(Now - m_aLastSoundPlayed[CHAT_CLIENT] >= time_freq() * 3 / 10)
		{
			bool PlaySound = CurrentLine.m_Team ? g_Config.m_SndTeamChat : g_Config.m_SndChat;
#if defined(CONF_VIDEORECORDER)
			if(IVideo::Current())
			{
				PlaySound &= (bool)g_Config.m_ClVideoShowChat;
			}
#endif
			if(PlaySound)
			{
				GameClient()->m_Sounds.Play(CSounds::CHN_GUI, SOUND_CHAT_CLIENT, 1.0f);
				m_aLastSoundPlayed[CHAT_CLIENT] = Now;
			}
		}
	}
}

void CChat::OnPrepareLines(float y)
{
	float x = 5.0f;
	float FontSize = this->FontSize();

	const bool IsScoreBoardOpen = GameClient()->m_Scoreboard.IsActive() && (Graphics()->ScreenAspect() > 1.7f); // only assume scoreboard when screen ratio is widescreen(something around 16:9)
	const bool ShowLargeArea = m_Show || (m_Mode != MODE_NONE && g_Config.m_ClShowChat == 1) || g_Config.m_ClShowChat == 2;
	const bool ForceRecreate = IsScoreBoardOpen != m_PrevScoreBoardShowed || ShowLargeArea != m_PrevShowChat;
	m_PrevScoreBoardShowed = IsScoreBoardOpen;
	m_PrevShowChat = ShowLargeArea;

	const int TeeSize = MessageTeeSize();
	float RealMsgPaddingX = MessagePaddingX();
	float RealMsgPaddingY = MessagePaddingY();
	float RealMsgPaddingTee = TeeSize + MESSAGE_TEE_PADDING_RIGHT;

	if(g_Config.m_ClChatOld)
	{
		RealMsgPaddingX = 0;
		RealMsgPaddingY = 0;
		RealMsgPaddingTee = 0;
	}

	int64_t Now = time();
	float LineWidth = (IsScoreBoardOpen ? std::max(85.0f, FontSize * 85.0f / 6.0f) : g_Config.m_ClChatWidth) - (RealMsgPaddingX * 1.5f) - RealMsgPaddingTee;

	float HeightLimit = IsScoreBoardOpen ? 180.0f : (m_PrevShowChat ? 50.0f : 200.0f);
	float Begin = x;
	float TextBegin = Begin + RealMsgPaddingX / 2.0f;
	int OffsetType = IsScoreBoardOpen ? 1 : 0;

	for(int LineOffset = m_ScrollOffset; LineOffset < m_NumLines; LineOffset++)
	{
		CLine &Line = m_aLines[((m_CurrentLine - LineOffset) + MAX_LINES) % MAX_LINES];
		if(!Line.m_Initialized)
			break;
		if(Now > Line.m_Time + 16 * time_freq() && !m_PrevShowChat && m_ScrollOffset == 0)
			break;

		if(Line.m_TextContainerIndex.Valid() && !ForceRecreate)
			continue;

		TextRender()->DeleteTextContainer(Line.m_TextContainerIndex);
		Graphics()->DeleteQuadContainer(Line.m_QuadContainerIndex);
		ClearLineSelection(Line);

		char aClientId[16] = "";
		if(g_Config.m_ClShowIds && Line.m_ClientId >= 0 && Line.m_aName[0] != '\0')
		{
			GameClient()->FormatClientId(Line.m_ClientId, aClientId, EClientIdFormat::INDENT_AUTO);
		}

		char aCount[12];
		if(Line.m_ClientId < 0)
			str_format(aCount, sizeof(aCount), "[%d] ", Line.m_TimesRepeated + 1);
		else
			str_format(aCount, sizeof(aCount), " [%d]", Line.m_TimesRepeated + 1);

		char aText[MAX_CHAT_LENGTH];
		const char *pText = LineMessageText(Line, aText, sizeof(aText));

		// get the y offset (calculate it if we haven't done that yet)
		if(Line.m_aYOffset[OffsetType] < 0.0f)
		{
			CTextCursor MeasureCursor;
			MeasureCursor.SetPosition(vec2(TextBegin, 0.0f));
			MeasureCursor.m_FontSize = FontSize;
			MeasureCursor.m_Flags = 0;
			MeasureCursor.m_LineWidth = LineWidth;

			if(Line.m_ClientId >= 0 && Line.m_aName[0] != '\0')
			{
				MeasureCursor.m_X += RealMsgPaddingTee;

				if(Line.m_Friend && g_Config.m_ClMessageFriend)
				{
					TextRender()->TextEx(&MeasureCursor, "♥ ");
				}
			}

			TextRender()->TextEx(&MeasureCursor, aClientId);
			TextRender()->TextEx(&MeasureCursor, Line.m_aName);
			if(Line.m_TimesRepeated > 0)
				TextRender()->TextEx(&MeasureCursor, aCount);

			if(Line.m_ClientId >= 0 && Line.m_aName[0] != '\0')
			{
				TextRender()->TextEx(&MeasureCursor, ": ");
			}

			CTextCursor AppendCursor = MeasureCursor;
			AppendCursor.m_LongestLineWidth = 0.0f;
			if(!IsScoreBoardOpen && !g_Config.m_ClChatOld)
			{
				AppendCursor.m_StartX = MeasureCursor.m_X;
				AppendCursor.m_LineWidth -= MeasureCursor.m_LongestLineWidth;
			}

			TextRender()->TextEx(&AppendCursor, pText);

			Line.m_aYOffset[OffsetType] = AppendCursor.Height() + RealMsgPaddingY;
		}

		y -= Line.m_aYOffset[OffsetType];

		// cut off if msgs waste too much space
		if(y < HeightLimit)
			break;

		// the position the text was created
		Line.m_TextYOffset = y + RealMsgPaddingY / 2.0f;

		int CurRenderFlags = TextRender()->GetRenderFlags();
		TextRender()->SetRenderFlags(CurRenderFlags | ETextRenderFlags::TEXT_RENDER_FLAG_NO_AUTOMATIC_QUAD_UPLOAD);

		// reset the cursor
		CTextCursor LineCursor;
		LineCursor.SetPosition(vec2(TextBegin, Line.m_TextYOffset));
		LineCursor.m_FontSize = FontSize;
		LineCursor.m_LineWidth = LineWidth;

		// Message is from valid player
		if(Line.m_ClientId >= 0 && Line.m_aName[0] != '\0')
		{
			LineCursor.m_X += RealMsgPaddingTee;

			if(Line.m_Friend && g_Config.m_ClMessageFriend)
			{
				TextRender()->TextColor(color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClMessageFriendColor)).WithAlpha(1.0f));
				TextRender()->CreateOrAppendTextContainer(Line.m_TextContainerIndex, &LineCursor, "♥ ");
			}
		}

		// render name
		ColorRGBA NameColor;
		if(Line.m_CustomColor)
			NameColor = *Line.m_CustomColor;
		else if(Line.m_ClientId == SERVER_MSG)
			NameColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClMessageSystemColor));
		else if(Line.m_ClientId == CLIENT_MSG)
			NameColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClMessageClientColor));
		else if(Line.m_Team)
			NameColor = CalculateNameColor(ColorHSLA(g_Config.m_ClMessageTeamColor));
		else if(Line.m_NameColor == TEAM_RED)
			NameColor = ColorRGBA(1.0f, 0.5f, 0.5f, 1.0f);
		else if(Line.m_NameColor == TEAM_BLUE)
			NameColor = ColorRGBA(0.7f, 0.7f, 1.0f, 1.0f);
		else if(Line.m_NameColor == TEAM_SPECTATORS)
			NameColor = ColorRGBA(0.75f, 0.5f, 0.75f, 1.0f);
		else if(Line.m_ClientId >= 0 && g_Config.m_ClChatTeamColors && GameClient()->m_Teams.Team(Line.m_ClientId))
			NameColor = GameClient()->GetDDTeamColor(GameClient()->m_Teams.Team(Line.m_ClientId), 0.75f);
		else
			NameColor = ColorRGBA(0.8f, 0.8f, 0.8f, 1.0f);

		TextRender()->TextColor(NameColor);
		TextRender()->CreateOrAppendTextContainer(Line.m_TextContainerIndex, &LineCursor, aClientId);
		TextRender()->CreateOrAppendTextContainer(Line.m_TextContainerIndex, &LineCursor, Line.m_aName);

		if(Line.m_TimesRepeated > 0)
		{
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 0.3f);
			TextRender()->CreateOrAppendTextContainer(Line.m_TextContainerIndex, &LineCursor, aCount);
		}

		if(Line.m_ClientId >= 0 && Line.m_aName[0] != '\0')
		{
			TextRender()->TextColor(NameColor);
			TextRender()->CreateOrAppendTextContainer(Line.m_TextContainerIndex, &LineCursor, ": ");
		}

		ColorRGBA Color;
		if(Line.m_CustomColor)
			Color = *Line.m_CustomColor;
		else if(Line.m_ClientId == SERVER_MSG)
			Color = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClMessageSystemColor));
		else if(Line.m_ClientId == CLIENT_MSG)
			Color = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClMessageClientColor));
		else if(Line.m_Highlighted)
			Color = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClMessageHighlightColor));
		else if(Line.m_Team)
			Color = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClMessageTeamColor));
		else // regular message
			Color = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClMessageColor));
		TextRender()->TextColor(Color);

		CTextCursor AppendCursor = LineCursor;
		AppendCursor.m_LongestLineWidth = 0.0f;
		if(!IsScoreBoardOpen && !g_Config.m_ClChatOld)
		{
			AppendCursor.m_StartX = LineCursor.m_X;
			AppendCursor.m_LineWidth -= LineCursor.m_LongestLineWidth;
		}

		TextRender()->CreateOrAppendTextContainer(Line.m_TextContainerIndex, &AppendCursor, pText);

		if(!g_Config.m_ClChatOld && (Line.m_aText[0] != '\0' || Line.m_aName[0] != '\0'))
		{
			float FullWidth = RealMsgPaddingX * 1.5f;
			if(!IsScoreBoardOpen && !g_Config.m_ClChatOld)
			{
				FullWidth += LineCursor.m_LongestLineWidth + AppendCursor.m_LongestLineWidth;
			}
			else
			{
				FullWidth += std::max(LineCursor.m_LongestLineWidth, AppendCursor.m_LongestLineWidth);
			}
			Graphics()->SetColor(1, 1, 1, 1);
			Line.m_QuadContainerIndex = Graphics()->CreateRectQuadContainer(Begin, y, FullWidth, Line.m_aYOffset[OffsetType], MessageRounding(), IGraphics::CORNER_ALL);
		}

		TextRender()->SetRenderFlags(CurRenderFlags);
		if(Line.m_TextContainerIndex.Valid())
			TextRender()->UploadTextContainer(Line.m_TextContainerIndex);
	}

	TextRender()->TextColor(TextRender()->DefaultTextColor());
}

void CChat::OnRender()
{
	if(Client()->State() != IClient::STATE_ONLINE && Client()->State() != IClient::STATE_DEMOPLAYBACK)
		return;

	// send pending chat messages
	if(m_PendingChatCounter > 0 && m_LastChatSend + time_freq() < time())
	{
		CHistoryEntry *pEntry = m_History.Last();
		for(int i = m_PendingChatCounter - 1; pEntry; --i, pEntry = m_History.Prev(pEntry))
		{
			if(i == 0)
			{
				SendChat(pEntry->m_Team, pEntry->m_aText);
				break;
			}
		}
		--m_PendingChatCounter;
	}

	const float Height = 300.0f;
	const float Width = Height * Graphics()->ScreenAspect();
	Graphics()->MapScreenToSize(Width, Height);

	const bool CalculatingSelection = m_Selecting || m_SelectionJustReleased;
	if(CalculatingSelection)
		m_SelectionRelease = ChatMousePos();
	vec2 SelectionPress = m_SelectionPress;
	vec2 SelectionRelease = m_SelectionRelease;
	if(SelectionPress.y > SelectionRelease.y || (SelectionPress.y == SelectionRelease.y && SelectionPress.x > SelectionRelease.x))
		std::swap(SelectionPress, SelectionRelease);
	std::vector<CSelectionRange> vNewSelectionRanges;

	float x = 5.0f;
	float y = 300.0f - 20.0f * FontSize() / 6.0f;
	float ScaledFontSize = FontSize() * (8.0f / 6.0f);
	if(m_Mode != MODE_NONE)
	{
		// render chat input
		CTextCursor InputCursor;
		InputCursor.SetPosition(vec2(x, y));
		InputCursor.m_FontSize = ScaledFontSize;
		InputCursor.m_LineWidth = Width - 190.0f;

		if(m_Mode == MODE_ALL)
			TextRender()->TextEx(&InputCursor, Localize("All"));
		else if(m_Mode == MODE_TEAM)
			TextRender()->TextEx(&InputCursor, Localize("Team"));
		else
			TextRender()->TextEx(&InputCursor, Localize("Chat"));

		TextRender()->TextEx(&InputCursor, ": ");

		const float MessageMaxWidth = InputCursor.m_LineWidth - (InputCursor.m_X - InputCursor.m_StartX);
		const CUIRect ClippingRect = {InputCursor.m_X, InputCursor.m_Y, MessageMaxWidth, 2.25f * InputCursor.m_FontSize};
		const float XScale = Graphics()->ScreenWidth() / Width;
		const float YScale = Graphics()->ScreenHeight() / Height;
		Graphics()->ClipEnable((int)(ClippingRect.x * XScale), (int)(ClippingRect.y * YScale), (int)(ClippingRect.w * XScale), (int)(ClippingRect.h * YScale));

		float ScrollOffset = m_Input.GetScrollOffset();
		float ScrollOffsetChange = m_Input.GetScrollOffsetChange();

		m_Input.Activate(EInputPriority::CHAT); // Ensure that the input is active
		const CUIRect InputCursorRect = {InputCursor.m_X, InputCursor.m_Y - ScrollOffset, 0.0f, 0.0f};
		const bool WasChanged = m_Input.WasChanged();
		const bool WasCursorChanged = m_Input.WasCursorChanged();
		const bool Changed = WasChanged || WasCursorChanged;
		const STextBoundingBox BoundingBox = m_Input.Render(&InputCursorRect, InputCursor.m_FontSize, TEXTALIGN_TL, Changed, MessageMaxWidth, 0.0f);

		Graphics()->ClipDisable();

		// Scroll up or down to keep the caret inside the clipping rect
		const float CaretPositionY = m_Input.GetCaretPosition().y - ScrollOffsetChange;
		if(CaretPositionY < ClippingRect.y)
			ScrollOffsetChange -= ClippingRect.y - CaretPositionY;
		else if(CaretPositionY + InputCursor.m_FontSize > ClippingRect.y + ClippingRect.h)
			ScrollOffsetChange += CaretPositionY + InputCursor.m_FontSize - (ClippingRect.y + ClippingRect.h);

		Ui()->DoSmoothScrollLogic(&ScrollOffset, &ScrollOffsetChange, ClippingRect.h, BoundingBox.m_H);

		m_Input.SetScrollOffset(ScrollOffset);
		m_Input.SetScrollOffsetChange(ScrollOffsetChange);

		// Autocompletion hint
		if(m_Input.GetString()[0] == '/' && m_Input.GetString()[1] != '\0' && !m_vServerCommands.empty())
		{
			for(const auto &Command : m_vServerCommands)
			{
				if(str_startswith_nocase(Command.m_aName, m_Input.GetString() + 1))
				{
					InputCursor.m_X = InputCursor.m_X + TextRender()->TextWidth(InputCursor.m_FontSize, m_Input.GetString(), -1, InputCursor.m_LineWidth);
					InputCursor.m_Y = m_Input.GetCaretPosition().y;
					TextRender()->TextColor(1.0f, 1.0f, 1.0f, 0.5f);
					TextRender()->TextEx(&InputCursor, Command.m_aName + str_length(m_Input.GetString() + 1));
					TextRender()->TextColor(TextRender()->DefaultTextColor());
					break;
				}
			}
		}
	}

#if defined(CONF_VIDEORECORDER)
	if(!((g_Config.m_ClShowChat && !IVideo::Current()) || (g_Config.m_ClVideoShowChat && IVideo::Current())))
#else
	if(!g_Config.m_ClShowChat)
#endif
		return;

	y -= ScaledFontSize;

	OnPrepareLines(y);

	bool IsScoreBoardOpen = GameClient()->m_Scoreboard.IsActive() && (Graphics()->ScreenAspect() > 1.7f); // only assume scoreboard when screen ratio is widescreen(something around 16:9)

	int64_t Now = time();
	float HeightLimit = IsScoreBoardOpen ? 180.0f : (m_PrevShowChat ? 50.0f : 200.0f);
	int OffsetType = IsScoreBoardOpen ? 1 : 0;

	float RealMsgPaddingX = MessagePaddingX();
	float RealMsgPaddingY = MessagePaddingY();

	if(g_Config.m_ClChatOld)
	{
		RealMsgPaddingX = 0;
		RealMsgPaddingY = 0;
	}

	const float RealMsgPaddingTee = g_Config.m_ClChatOld ? 0.0f : MessageTeeSize() + MESSAGE_TEE_PADDING_RIGHT;
	const float LineWidth = (IsScoreBoardOpen ? std::max(85.0f, FontSize() * 85.0f / 6.0f) : g_Config.m_ClChatWidth) - (RealMsgPaddingX * 1.5f) - RealMsgPaddingTee;
	const float TextBegin = x + RealMsgPaddingX / 2.0f;
	const ColorRGBA OldSelectionColor = TextRender()->GetTextSelectionColor();

	const float ChatBottom = y;
	int VisibleLines = 0;
	int LastLineOffset = m_ScrollOffset - 1;

	for(int LineOffset = m_ScrollOffset; LineOffset < m_NumLines; LineOffset++)
	{
		CLine &Line = m_aLines[((m_CurrentLine - LineOffset) + MAX_LINES) % MAX_LINES];
		if(!Line.m_Initialized)
			break;
		if(Now > Line.m_Time + 16 * time_freq() && !m_PrevShowChat && m_ScrollOffset == 0)
			break;

		y -= Line.m_aYOffset[OffsetType];

		// cut off if msgs waste too much space
		if(y < HeightLimit)
			break;

		++VisibleLines;

		float Blend = Now > Line.m_Time + 14 * time_freq() && !m_PrevShowChat ? 1.0f - (Now - Line.m_Time - 14 * time_freq()) / (2.0f * time_freq()) : 1.0f;

		// Draw backgrounds for messages in one batch
		if(!g_Config.m_ClChatOld)
		{
			Graphics()->TextureClear();
			if(Line.m_QuadContainerIndex != -1)
			{
				Graphics()->SetColor(color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClChatBackgroundColor, true)).WithMultipliedAlpha(Blend));
				Graphics()->RenderQuadContainerEx(Line.m_QuadContainerIndex, 0, -1, 0, ((y + RealMsgPaddingY / 2.0f) - Line.m_TextYOffset));
			}
		}

		if(Line.m_TextContainerIndex.Valid())
		{
			if(!g_Config.m_ClChatOld && Line.m_pManagedTeeRenderInfo != nullptr)
			{
				CTeeRenderInfo &TeeRenderInfo = Line.m_pManagedTeeRenderInfo->TeeRenderInfo();
				const int TeeSize = MessageTeeSize();
				TeeRenderInfo.m_Size = TeeSize;

				float RowHeight = FontSize() + RealMsgPaddingY;
				float OffsetTeeY = TeeSize / 2.0f;
				float FullHeightMinusTee = RowHeight - TeeSize;

				RenderTools()->RenderIdleTeeAtCenter(&TeeRenderInfo, vec2(x + (RealMsgPaddingX + TeeSize) / 2.0f, y + OffsetTeeY + FullHeightMinusTee / 2.0f), EMOTE_NORMAL, vec2(1, 0.1f), Blend);
			}

			const ColorRGBA TextColor = TextRender()->DefaultTextColor().WithMultipliedAlpha(Blend);
			const ColorRGBA TextOutlineColor = TextRender()->DefaultTextOutlineColor().WithMultipliedAlpha(Blend);
			TextRender()->RenderTextContainer(Line.m_TextContainerIndex, TextColor, TextOutlineColor, 0, (y + RealMsgPaddingY / 2.0f) - Line.m_TextYOffset);
		}

		const float TextRenderOffsetY = (y + RealMsgPaddingY / 2.0f) - Line.m_TextYOffset;
		int RangeStart = -1;
		int RangeEnd = -1;
		if(!CalculatingSelection)
		{
			for(const CSelectionRange &Range : m_vSelectionRanges)
			{
				if(Range.m_LineId == Line.m_Id)
				{
					RangeStart = Range.m_StartChar;
					RangeEnd = Range.m_EndChar;
					break;
				}
			}
		}

		if(CalculatingSelection || RangeStart >= 0 || Line.m_SelectionStartChar >= 0 || Line.m_PrefixSelectionContainerIndex.Valid() || Line.m_BodySelectionContainerIndex.Valid())
		{
			if(CalculatingSelection)
			{
				char aPrefix[128];
				char aFullText[MAX_CHAT_LENGTH + 256];
				LinePrefixText(Line, aPrefix, sizeof(aPrefix));
				LineSelectionText(Line, aFullText, sizeof(aFullText));
				const size_t PrefixBytes = str_length(aPrefix);
				const int PrefixChars = (int)str_utf8_offset_bytes_to_chars(aPrefix, PrefixBytes);
				const int TotalChars = (int)str_utf8_offset_bytes_to_chars(aFullText, str_length(aFullText));

				CTextCursor PrefixCursor, BodyCursor;
				PrepareSelectionCursors(Line, vec2(TextBegin, Line.m_TextYOffset), LineWidth, RealMsgPaddingTee, IsScoreBoardOpen, PrefixCursor, BodyCursor);

				const vec2 MouseOffset(0.0f, -TextRenderOffsetY);
				const vec2 PressMouse = SelectionPress + MouseOffset;
				const vec2 ReleaseMouse = SelectionRelease + MouseOffset;

				int PrefixRangeStart = -1;
				int PrefixRangeEnd = -1;
				if(CalculateSegmentRange(PrefixCursor, aFullText, (int)PrefixBytes, PressMouse, ReleaseMouse, PrefixRangeStart, PrefixRangeEnd))
				{
					RangeStart = PrefixRangeStart;
					RangeEnd = PrefixRangeEnd;
				}

				int BodyRangeStart = -1;
				int BodyRangeEnd = -1;
				if(CalculateSegmentRange(BodyCursor, aFullText + PrefixBytes, -1, PressMouse, ReleaseMouse, BodyRangeStart, BodyRangeEnd))
				{
					BodyRangeStart += PrefixChars;
					BodyRangeEnd += PrefixChars;
					RangeStart = RangeStart < 0 ? BodyRangeStart : std::min(RangeStart, BodyRangeStart);
					RangeEnd = RangeEnd < 0 ? BodyRangeEnd : std::max(RangeEnd, BodyRangeEnd);
				}

				if(RangeStart >= 0 && RangeEnd > RangeStart)
				{
					RangeStart = std::clamp(RangeStart, 0, TotalChars);
					RangeEnd = std::clamp(RangeEnd, RangeStart, TotalChars);
				}
				if(RangeStart < 0 || RangeEnd <= RangeStart)
				{
					RangeStart = -1;
					RangeEnd = -1;
				}
				else
				{
					CSelectionRange Range;
					Range.m_LineId = Line.m_Id;
					Range.m_StartChar = RangeStart;
					Range.m_EndChar = RangeEnd;
					const size_t ByteStart = str_utf8_offset_chars_to_bytes(aFullText, RangeStart);
					const size_t ByteEnd = str_utf8_offset_chars_to_bytes(aFullText, RangeEnd);
					Range.m_Text.assign(aFullText + ByteStart, ByteEnd - ByteStart);
					vNewSelectionRanges.push_back(std::move(Range));
				}
			}

			UpdateLineSelection(Line, RangeStart, RangeEnd, vec2(TextBegin, Line.m_TextYOffset), LineWidth, RealMsgPaddingTee, IsScoreBoardOpen);
		}

		if(Line.m_PrefixSelectionContainerIndex.Valid() || Line.m_BodySelectionContainerIndex.Valid())
		{
			TextRender()->TextSelectionColor(TextRender()->DefaultTextSelectionColor().WithMultipliedAlpha(Blend));
			const ColorRGBA TransparentColor(0.0f, 0.0f, 0.0f, 0.0f);
			if(Line.m_PrefixSelectionContainerIndex.Valid())
				TextRender()->RenderTextContainer(Line.m_PrefixSelectionContainerIndex, TransparentColor, TransparentColor, 0, TextRenderOffsetY);
			if(Line.m_BodySelectionContainerIndex.Valid())
				TextRender()->RenderTextContainer(Line.m_BodySelectionContainerIndex, TransparentColor, TransparentColor, 0, TextRenderOffsetY);
		}

		LastLineOffset = LineOffset;
	}

	TextRender()->TextSelectionColor(OldSelectionColor);

	if(CalculatingSelection)
	{
		for(const CSelectionRange &Range : m_vSelectionRanges)
		{
			if(Range.m_LineId < m_NextLineId - m_NumLines + 1 || Range.m_LineId > m_NextLineId)
				continue;

			const int LineOffset = (int)(m_NextLineId - Range.m_LineId);
			if(LineOffset >= m_ScrollOffset && LineOffset <= LastLineOffset)
				continue;

			const CLine &Line = m_aLines[(m_CurrentLine - LineOffset + MAX_LINES) % MAX_LINES];
			if(!Line.m_Initialized || Line.m_Id != Range.m_LineId)
				continue;

			vNewSelectionRanges.push_back(Range);
		}

		std::sort(vNewSelectionRanges.begin(), vNewSelectionRanges.end(), [](const CSelectionRange &A, const CSelectionRange &B) { return A.m_LineId < B.m_LineId; });
		m_vSelectionRanges = std::move(vNewSelectionRanges);
		m_SelectionJustReleased = false;
	}

	if(m_ScrollOffset > 0 && m_NumLines > 1)
	{
		const float TrackHeight = (ChatBottom - HeightLimit) / 2.0f;
		if(TrackHeight > 0.0f)
		{
			const float TrackTop = ChatBottom - TrackHeight;
			const float PanelX = 1.0f;
			const float PanelWidth = 2.5f;
			Graphics()->DrawRect(PanelX, TrackTop, PanelWidth, TrackHeight, ColorRGBA(0.0f, 0.0f, 0.0f, 0.35f), IGraphics::CORNER_ALL, 1.0f);

			const float ScrollFraction = (float)m_ScrollOffset / (m_NumLines - 1);
			const float ThumbHeight = std::clamp(TrackHeight * std::max(1, VisibleLines) / (float)m_NumLines, 8.0f, TrackHeight);
			const float ThumbBottom = ChatBottom - ScrollFraction * (TrackHeight - ThumbHeight);
			Graphics()->DrawRect(PanelX, ThumbBottom - ThumbHeight, PanelWidth, ThumbHeight, ColorRGBA(1.0f, 1.0f, 1.0f, 0.7f), IGraphics::CORNER_ALL, 1.0f);
		}
	}
}

void CChat::EnsureCoherentFontSize() const
{
	// Adjust font size based on width
	if(g_Config.m_ClChatWidth / (float)g_Config.m_ClChatFontSize >= CHAT_FONTSIZE_WIDTH_RATIO)
		return;

	// We want to keep a ration between font size and font width so that we don't have a weird rendering
	g_Config.m_ClChatFontSize = g_Config.m_ClChatWidth / CHAT_FONTSIZE_WIDTH_RATIO;
}

void CChat::EnsureCoherentWidth() const
{
	// Adjust width based on font size
	if(g_Config.m_ClChatWidth / (float)g_Config.m_ClChatFontSize >= CHAT_FONTSIZE_WIDTH_RATIO)
		return;

	// We want to keep a ration between font size and font width so that we don't have a weird rendering
	g_Config.m_ClChatWidth = CHAT_FONTSIZE_WIDTH_RATIO * g_Config.m_ClChatFontSize;
}

// ----- send functions -----

void CChat::SendChat(int Team, const char *pLine)
{
	// don't send empty messages
	if(*str_utf8_skip_whitespaces(pLine) == '\0')
		return;

	m_LastChatSend = time();

	if(GameClient()->Client()->IsSixup())
	{
		protocol7::CNetMsg_Cl_Say Msg7;
		Msg7.m_Mode = Team == 1 ? protocol7::CHAT_TEAM : protocol7::CHAT_ALL;
		Msg7.m_Target = -1;
		Msg7.m_pMessage = pLine;
		Client()->SendPackMsgActive(&Msg7, MSGFLAG_VITAL, true);
		return;
	}

	// send chat message
	CNetMsg_Cl_Say Msg;
	Msg.m_Team = Team;
	Msg.m_pMessage = pLine;
	Client()->SendPackMsgActive(&Msg, MSGFLAG_VITAL);
}

void CChat::SendChatQueued(const char *pLine)
{
	if(!pLine || str_length(pLine) < 1)
		return;

	bool AddEntry = false;

	if(m_LastChatSend + time_freq() < time())
	{
		SendChat(m_Mode == MODE_ALL ? 0 : 1, pLine);
		AddEntry = true;
	}
	else if(m_PendingChatCounter < 3)
	{
		++m_PendingChatCounter;
		AddEntry = true;
	}

	if(AddEntry)
	{
		const int Length = str_length(pLine);
		CHistoryEntry *pEntry = m_History.Allocate(sizeof(CHistoryEntry) + Length);
		pEntry->m_Team = m_Mode == MODE_ALL ? 0 : 1;
		str_copy(pEntry->m_aText, pLine, Length + 1);
	}
}
