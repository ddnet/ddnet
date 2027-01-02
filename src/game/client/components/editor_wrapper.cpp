#include "editor_wrapper.h"

#include <game/editor/editor.h>

void CEditorWrapper::OnConsoleInit()
{
	m_pEditor = new CEditor;
}

void CEditorWrapper::OnInit()
{
	m_pEditor->OnInit(GameClient());
}

void CEditorWrapper::OnShutdown()
{
	delete m_pEditor;
	m_pEditor = nullptr;
}

void CEditorWrapper::OnReset()
{
	m_pEditor->ResetMentions();
	m_pEditor->ResetIngameMoved();
}

void CEditorWrapper::OnWindowResize()
{
	m_pEditor->OnWindowResize();
}

void CEditorWrapper::OnUpdate()
{
	m_pEditor->OnUpdate();
}

void CEditorWrapper::OnRender()
{
	m_pEditor->OnRender();
}

bool CEditorWrapper::OnCursorMove(float x, float y, IInput::ECursorType CursorType)
{
	m_pEditor->OnCursorMove(x, y, CursorType);
	return true;
}

bool CEditorWrapper::OnInput(const IInput::CEvent &Event)
{
	m_pEditor->OnInput(Event);
	return true;
}

bool CEditorWrapper::HasUnsavedData() const
{
	return m_pEditor->HasUnsavedData();
}
