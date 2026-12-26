#include "test.h"

#include <base/io.h>
#include <base/str.h>

#include <engine/storage.h>

#include <game/server/teehistorian_file.h>

#include <gtest/gtest.h>

#include <cstdlib>
#include <memory>
#include <string>

class TeeHistorianFile : public ::testing::Test // NOLINT(readability-identifier-naming)
{
protected:
	CTestInfo m_Info;
	std::unique_ptr<IStorage> m_pStorage;
	CTeeHistorianFile m_File;
	std::string m_Written;

	TeeHistorianFile()
	{
		m_Info.m_DeleteTestStorageFilesOnSuccess = true;
		m_pStorage = m_Info.CreateTestStorage();
	}

	void Write(const char *pText)
	{
		m_File.Write(pText, str_length(pText));
		m_Written += pText;
	}

	bool Exists(const char *pFilename)
	{
		return m_pStorage->FileExists(pFilename, IStorage::TYPE_SAVE);
	}

	std::string Read(const char *pFilename)
	{
		void *pData;
		unsigned Size;
		if(!m_pStorage->ReadFile(pFilename, IStorage::TYPE_SAVE, &pData, &Size))
		{
			ADD_FAILURE() << "failed to read " << pFilename;
			return "";
		}
		std::string Result((const char *)pData, Size);
		free(pData);
		return Result;
	}
};

TEST_F(TeeHistorianFile, SplitsOnlyAtMaxSize)
{
	ASSERT_TRUE(m_File.Open(m_pStorage.get(), "a"));
	Write("123");
	m_File.SplitIfNeeded(4);
	Write("4");
	m_File.SplitIfNeeded(4);
	Write("5");
	m_File.SplitIfNeeded(4);
	EXPECT_EQ(m_File.Close(), 0);

	EXPECT_EQ(Read("a"), "1234");
	EXPECT_EQ(Read("a.part0001"), "5");
	EXPECT_FALSE(Exists("a.part0002"));
}

TEST_F(TeeHistorianFile, ConcatenatedPartsAreTheRecording)
{
	ASSERT_TRUE(m_File.Open(m_pStorage.get(), "a"));
	for(int i = 0; i < 1000; i++)
	{
		char aText[32];
		str_format(aText, sizeof(aText), "chunk %d,", i);
		Write(aText);
		m_File.SplitIfNeeded(1500);
	}
	EXPECT_EQ(m_File.Close(), 0);

	std::string Joined = Read("a");
	int NumParts = 0;
	while(true)
	{
		char aFilename[32];
		str_format(aFilename, sizeof(aFilename), "a.part%04d", NumParts + 1);
		if(!Exists(aFilename))
			break;
		Joined += Read(aFilename);
		NumParts++;
	}
	EXPECT_GT(NumParts, 5);
	EXPECT_EQ(Joined, m_Written);
}

TEST_F(TeeHistorianFile, KeepsCurrentFileIfNextCannotBeOpened)
{
	ASSERT_TRUE(m_pStorage->CreateFolder("a.part0001", IStorage::TYPE_SAVE));
	ASSERT_TRUE(m_File.Open(m_pStorage.get(), "a"));
	Write("1234");
	m_File.SplitIfNeeded(4);
	Write("5");
	EXPECT_EQ(m_File.Error(), 0);

	ASSERT_TRUE(m_pStorage->RemoveFolder("a.part0001", IStorage::TYPE_SAVE));
	m_File.SplitIfNeeded(4);
	EXPECT_FALSE(Exists("a.part0001"));
	Write("678");
	m_File.SplitIfNeeded(4);
	Write("9");
	EXPECT_EQ(m_File.Close(), 0);

	EXPECT_EQ(Read("a"), "12345678");
	EXPECT_EQ(Read("a.part0001"), "9");
}
