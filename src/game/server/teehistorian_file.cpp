#include "teehistorian_file.h"

#include <base/aio.h>
#include <base/dbg.h>
#include <base/io.h>
#include <base/log.h>
#include <base/str.h>

#include <engine/storage.h>

ASYNCIO *CTeeHistorianFile::OpenAsync(IStorage *pStorage, const char *pFilename)
{
	IOHANDLE File = pStorage->OpenFile(pFilename, IOFLAG_WRITE, IStorage::TYPE_SAVE);
	if(!File)
	{
		return nullptr;
	}
	return aio_new(File);
}

bool CTeeHistorianFile::Open(IStorage *pStorage, const char *pFilename)
{
	dbg_assert(m_pFile == nullptr, "teehistorian file already open");

	m_pStorage = pStorage;
	str_copy(m_aFilename, pFilename);
	m_Size = 0;
	m_NumParts = 0;
	m_FinishedFilesError = 0;
	m_pFile = OpenAsync(m_pStorage, m_aFilename);
	return m_pFile != nullptr;
}

void CTeeHistorianFile::Write(const void *pData, int DataSize)
{
	aio_write(m_pFile, pData, DataSize);
	m_Size += DataSize;
}

void CTeeHistorianFile::SplitIfNeeded(int64_t MaxSize)
{
	if(m_Size < MaxSize)
	{
		return;
	}
	m_Size = 0;

	// Zero-padded so that sorting by name gives the order for concatenation.
	char aFilename[IO_MAX_PATH_LENGTH];
	str_format(aFilename, sizeof(aFilename), "%s.part%04d", m_aFilename, m_NumParts + 1);
	ASYNCIO *pNewFile = OpenAsync(m_pStorage, aFilename);
	if(!pNewFile)
	{
		log_error("teehistorian", "failed to open '%s', continuing in the current file", aFilename);
		return;
	}
	m_NumParts++;
	log_info("teehistorian", "continuing in '%s'", aFilename);

	FinishPreviousFile();
	aio_close(m_pFile);
	m_pPreviousFile = m_pFile;
	m_pFile = pNewFile;
}

void CTeeHistorianFile::FinishPreviousFile()
{
	if(!m_pPreviousFile)
	{
		return;
	}
	aio_wait(m_pPreviousFile);
	if(!m_FinishedFilesError)
	{
		m_FinishedFilesError = aio_error(m_pPreviousFile);
	}
	aio_free(m_pPreviousFile);
	m_pPreviousFile = nullptr;
}

int CTeeHistorianFile::Error() const
{
	if(m_FinishedFilesError)
	{
		return m_FinishedFilesError;
	}
	if(m_pPreviousFile)
	{
		const int PreviousError = aio_error(m_pPreviousFile);
		if(PreviousError)
		{
			return PreviousError;
		}
	}
	return aio_error(m_pFile);
}

int CTeeHistorianFile::Close()
{
	aio_close(m_pFile);
	aio_wait(m_pFile);
	FinishPreviousFile();
	const int Result = Error();
	aio_free(m_pFile);
	m_pFile = nullptr;
	return Result;
}
