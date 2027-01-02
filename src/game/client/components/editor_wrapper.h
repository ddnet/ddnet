#ifndef GAME_CLIENT_COMPONENTS_EDITOR_WRAPPER_H
#define GAME_CLIENT_COMPONENTS_EDITOR_WRAPPER_H

#include <game/client/component.h>

class CEditor;

class CEditorWrapper : public CComponent
{
public:
	int Sizeof() const override { return sizeof(*this); }
	void OnConsoleInit() override;
	void OnInit() override;
	void OnShutdown() override;
	void OnReset() override;
	void OnWindowResize() override;
	void OnUpdate() override;
	void OnRender() override;
	bool OnCursorMove(float x, float y, IInput::ECursorType CursorType) override;
	bool OnInput(const IInput::CEvent &Event) override;

	bool HasUnsavedData() const;

	CEditor *Editor() { return m_pEditor; }
	const CEditor *Editor() const { return m_pEditor; }

private:
	CEditor *m_pEditor = nullptr;
};

#endif
