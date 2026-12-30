/*
 * Windows PortCls WaveRT & Topology Audio Miniport for Soundcore LDAC A2DP.
 *
 * Exposes a real Windows Audio playback endpoint (Headphones) supporting
 * 44.1 / 48 / 96 kHz, 16 / 24-bit Stereo PCM, reads frames from the WaveRT
 * cyclic ring buffer on a 10ms kernel pump, encodes via Sony libldac, and
 * transmits RTP/AVDTP media packets over the BTHPORT L2CAP Media channel.
 */

#include <initguid.h>
#include <portcls.h>
#include <ks.h>
#include <ksmedia.h>
#include <stdunk.h>
#include "driver.h"

#define L4NC_AUDIO_TAG 'A4NL'
#define L4NC_PUMP_PERIOD_MS 10

/* Supported PCM format ranges: 44.1 / 48 / 96 kHz, 16-bit & 24-bit Stereo */
static KSDATARANGE_AUDIO g_WaveRenderDataRanges[] = {
    {
        {
            sizeof(KSDATARANGE_AUDIO),
            0,
            0,
            0,
            STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO),
            STATICGUIDOF(KSDATAFORMAT_SUBTYPE_PCM),
            STATICGUIDOF(KSDATAFORMAT_SPECIFIER_WAVEFORMATEX)
        },
        2,      /* Max channels: Stereo */
        16,     /* Min bits per sample */
        24,     /* Max bits per sample */
        44100,  /* Min sample rate */
        96000   /* Max sample rate */
    }
};

static PKSDATARANGE g_WaveRenderDataRangePtrs[] = {
    (PKSDATARANGE)&g_WaveRenderDataRanges[0]
};

static KSDATARANGE g_BridgeDataRanges[] = {
    {
        sizeof(KSDATARANGE),
        0,
        0,
        0,
        STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO),
        STATICGUIDOF(KSDATAFORMAT_SUBTYPE_ANALOG),
        STATICGUIDOF(KSDATAFORMAT_SPECIFIER_NONE)
    }
};

static PKSDATARANGE g_BridgeDataRangePtrs[] = {
    &g_BridgeDataRanges[0]
};

static PCPIN_DESCRIPTOR g_WavePins[] = {
    /* Pin 0: Host Render Sink (WASAPI -> WaveRT Ring Buffer) */
    {
        1, 1, 0,
        NULL,
        {
            0, NULL, 0, NULL,
            SIZEOF_ARRAY(g_WaveRenderDataRangePtrs), g_WaveRenderDataRangePtrs,
            KSPIN_DATAFLOW_IN,
            KSPIN_COMMUNICATION_SINK,
            &KSCATEGORY_AUDIO,
            NULL,
            0
        }
    },
    /* Pin 1: Bridge Output -> Topology Miniport */
    {
        0, 0, 0,
        NULL,
        {
            0, NULL, 0, NULL,
            SIZEOF_ARRAY(g_BridgeDataRangePtrs), g_BridgeDataRangePtrs,
            KSPIN_DATAFLOW_OUT,
            KSPIN_COMMUNICATION_NONE,
            &KSCATEGORY_AUDIO,
            NULL,
            0
        }
    }
};

static PCCONNECTION_DESCRIPTOR g_WaveConnections[] = {
    { PCFILTER_NODE, 0, PCFILTER_NODE, 1 }
};

static PCFILTER_DESCRIPTOR g_WaveFilterDesc = {
    0,
    NULL,
    sizeof(PCPIN_DESCRIPTOR),
    SIZEOF_ARRAY(g_WavePins),
    g_WavePins,
    0, 0, NULL,
    SIZEOF_ARRAY(g_WaveConnections),
    g_WaveConnections,
    0, NULL
};

/* Topology Miniport Descriptor (Bridge In -> Headphones Jack Out) */
static PCPIN_DESCRIPTOR g_TopoPins[] = {
    {
        0, 0, 0,
        NULL,
        {
            0, NULL, 0, NULL,
            SIZEOF_ARRAY(g_BridgeDataRangePtrs), g_BridgeDataRangePtrs,
            KSPIN_DATAFLOW_IN,
            KSPIN_COMMUNICATION_NONE,
            &KSCATEGORY_AUDIO,
            NULL,
            0
        }
    },
    {
        0, 0, 0,
        NULL,
        {
            0, NULL, 0, NULL,
            SIZEOF_ARRAY(g_BridgeDataRangePtrs), g_BridgeDataRangePtrs,
            KSPIN_DATAFLOW_OUT,
            KSPIN_COMMUNICATION_NONE,
            &KSNODETYPE_HEADPHONES,
            NULL,
            0
        }
    }
};

static PCCONNECTION_DESCRIPTOR g_TopoConnections[] = {
    { PCFILTER_NODE, 0, PCFILTER_NODE, 1 }
};

static PCFILTER_DESCRIPTOR g_TopoFilterDesc = {
    0,
    NULL,
    sizeof(PCPIN_DESCRIPTOR),
    SIZEOF_ARRAY(g_TopoPins),
    g_TopoPins,
    0, 0, NULL,
    SIZEOF_ARRAY(g_TopoConnections),
    g_TopoConnections,
    0, NULL
};

/* =========================================================================
 * PCM -> libldac -> L2CAP Media Channel Pump
 * ========================================================================= */
extern "C" NTSTATUS
L4ncAudioProcessPcmChunk(
    _In_ PL4NC_DEVICE_CONTEXT Ctx,
    _In_reads_bytes_(PcmBytes) const UCHAR* PcmData,
    _In_ ULONG PcmBytes
)
{
    if (Ctx == NULL || PcmData == NULL || PcmBytes == 0) {
        return STATUS_INVALID_PARAMETER;
    }

    UCHAR rtpBuf[1024];
    ULONG rtpLen = 0;

    if (Ctx->Status.ActiveCodec == L4NC_CODEC_LDAC && Ctx->LdacEnc.Initialized) {
        NTSTATUS st = L4ncLdacEncodeAndPacketize(
            Ctx, PcmData, PcmBytes, rtpBuf, sizeof(rtpBuf), &rtpLen);
        if (!NT_SUCCESS(st)) {
            return st;
        }
        if (rtpLen > 13 && Ctx->MediaChannel != NULL) {
            return L4ncL2capSendBuffer(Ctx, Ctx->MediaChannel, rtpBuf, rtpLen);
        }
    }
    return STATUS_SUCCESS;
}

/* =========================================================================
 * WaveRT Render Stream (IMiniportWaveRTStream)
 * ========================================================================= */
class CL4ncWaveRTStream :
    public IMiniportWaveRTStream,
    public CUnknown
{
private:
    PL4NC_DEVICE_CONTEXT m_DevCtx;
    PPORTWAVERTSTREAM    m_PortStream;
    PMDL                 m_AudioMdl;
    PUCHAR               m_RingBuffer;
    ULONG                m_RingSize;
    ULONG                m_PlayPos;
    ULONG                m_SampleRate;
    ULONG                m_BlockAlign;
    KSSTATE              m_State;
    KTIMER               m_PumpTimer;
    KDPC                 m_PumpDpc;
    PIO_WORKITEM         m_WorkItem;
    LONG                 m_WorkPending;

    static VOID PumpDpcRoutine(
        _In_ PKDPC Dpc,
        _In_opt_ PVOID DeferredContext,
        _In_opt_ PVOID SystemArgument1,
        _In_opt_ PVOID SystemArgument2
    )
    {
        UNREFERENCED_PARAMETER(Dpc);
        UNREFERENCED_PARAMETER(SystemArgument1);
        UNREFERENCED_PARAMETER(SystemArgument2);

        CL4ncWaveRTStream* self = (CL4ncWaveRTStream*)DeferredContext;
        if (self != NULL && self->m_State == KSSTATE_RUN && self->m_WorkItem != NULL) {
            if (InterlockedCompareExchange(&self->m_WorkPending, 1, 0) == 0) {
                IoQueueWorkItem(self->m_WorkItem, PumpWorkRoutine, DelayedWorkQueue, self);
            }
        }
    }

    static VOID PumpWorkRoutine(
        _In_ PDEVICE_OBJECT DeviceObject,
        _In_opt_ PVOID Context
    )
    {
        UNREFERENCED_PARAMETER(DeviceObject);
        CL4ncWaveRTStream* self = (CL4ncWaveRTStream*)Context;
        if (self != NULL) {
            self->DrainRingToBluetooth();
            InterlockedExchange(&self->m_WorkPending, 0);
        }
    }

    VOID DrainRingToBluetooth()
    {
        if (m_RingBuffer == NULL || m_RingSize == 0 || m_State != KSSTATE_RUN) {
            return;
        }
        ULONG bytesPerTick = (m_SampleRate * m_BlockAlign * L4NC_PUMP_PERIOD_MS) / 1000;
        if (bytesPerTick == 0 || bytesPerTick > m_RingSize) {
            return;
        }

        ULONG offset = m_PlayPos % m_RingSize;
        ULONG chunk = bytesPerTick;
        if (offset + chunk > m_RingSize) {
            chunk = m_RingSize - offset;
        }

        (VOID)L4ncAudioProcessPcmChunk(m_DevCtx, m_RingBuffer + offset, chunk);
        m_PlayPos = (m_PlayPos + chunk) % m_RingSize;
    }

public:
    DECLARE_STD_UNKNOWN();

    CL4ncWaveRTStream(_In_opt_ PUNKNOWN OuterUnknown)
        : CUnknown(OuterUnknown),
          m_DevCtx(NULL),
          m_PortStream(NULL),
          m_AudioMdl(NULL),
          m_RingBuffer(NULL),
          m_RingSize(0),
          m_PlayPos(0),
          m_SampleRate(48000),
          m_BlockAlign(4),
          m_State(KSSTATE_STOP),
          m_WorkItem(NULL),
          m_WorkPending(0)
    {
        KeInitializeTimer(&m_PumpTimer);
        KeInitializeDpc(&m_PumpDpc, PumpDpcRoutine, this);
    }

    ~CL4ncWaveRTStream()
    {
        KeCancelTimer(&m_PumpTimer);
        if (m_WorkItem != NULL) {
            IoFreeWorkItem(m_WorkItem);
            m_WorkItem = NULL;
        }
        if (m_PortStream != NULL) {
            m_PortStream->Release();
            m_PortStream = NULL;
        }
    }

    NTSTATUS Init(
        _In_ PL4NC_DEVICE_CONTEXT DevCtx,
        _In_ PPORTWAVERTSTREAM PortStream,
        _In_ PKSDATAFORMAT DataFormat
    )
    {
        m_DevCtx = DevCtx;
        m_PortStream = PortStream;
        m_PortStream->AddRef();

        if (DataFormat != NULL &&
            DataFormat->FormatSize >= sizeof(KSDATAFORMAT_WAVEFORMATEX))
        {
            PWAVEFORMATEX wfx = &((PKSDATAFORMAT_WAVEFORMATEX)DataFormat)->WaveFormatEx;
            m_SampleRate = wfx->nSamplesPerSec ? wfx->nSamplesPerSec : 48000;
            m_BlockAlign = wfx->nBlockAlign ? wfx->nBlockAlign : 4;
        }

        if (DevCtx != NULL && DevCtx->WdmFdo != NULL) {
            m_WorkItem = IoAllocateWorkItem(DevCtx->WdmFdo);
        }
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(NTSTATUS) AllocateAudioBuffer(
        _In_ ULONG RequestedSize,
        _Out_ PMDL* AudioBufferMdl,
        _Out_ ULONG* ActualSize,
        _Out_ ULONG* OffsetFromFirstPage,
        _Out_ MEMORY_CACHING_TYPE* CacheType
    )
    {
        PHYSICAL_ADDRESS low = { 0 };
        PHYSICAL_ADDRESS high;
        high.QuadPart = -1;
        PHYSICAL_ADDRESS skip = { 0 };

        ULONG size = (RequestedSize < PAGE_SIZE) ? PAGE_SIZE : RequestedSize;
        PMDL mdl = m_PortStream->AllocatePagesForMdl(high, size);
        if (mdl == NULL) {
            UNREFERENCED_PARAMETER(low);
            UNREFERENCED_PARAMETER(skip);
            return STATUS_INSUFFICIENT_RESOURCES;
        }

        m_AudioMdl = mdl;
        m_RingBuffer = (PUCHAR)MmGetSystemAddressForMdlSafe(mdl, NormalPagePriority);
        m_RingSize = size;
        m_PlayPos = 0;

        *AudioBufferMdl = mdl;
        *ActualSize = size;
        *OffsetFromFirstPage = 0;
        *CacheType = MmCached;
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(VOID) FreeAudioBuffer(
        _In_opt_ PMDL AudioBufferMdl,
        _In_ ULONG BufferSize
    )
    {
        UNREFERENCED_PARAMETER(BufferSize);
        if (AudioBufferMdl != NULL) {
            m_PortStream->FreePagesFromMdl(AudioBufferMdl);
        }
        m_AudioMdl = NULL;
        m_RingBuffer = NULL;
        m_RingSize = 0;
    }

    STDMETHODIMP_(VOID) GetHWLatency(_Out_ KSRTAUDIO_HWLATENCY* hwLatency)
    {
        hwLatency->FifoSize = 1024;
        hwLatency->ChipsetDelay = 0;
        hwLatency->CodecDelay = 20; /* ~20ms Bluetooth A2DP LDAC encode/tx latency */
    }

    STDMETHODIMP_(NTSTATUS) GetPositionRegister(_Out_ KSRTAUDIO_HWREGISTER* Register)
    {
        UNREFERENCED_PARAMETER(Register);
        return STATUS_UNSUCCESSFUL; /* Position polled via GetPosition */
    }

    STDMETHODIMP_(NTSTATUS) GetClockRegister(_Out_ KSRTAUDIO_HWREGISTER* Register)
    {
        UNREFERENCED_PARAMETER(Register);
        return STATUS_UNSUCCESSFUL;
    }

    STDMETHODIMP_(NTSTATUS) SetFormat(_In_ PKSDATAFORMAT DataFormat)
    {
        if (DataFormat != NULL &&
            DataFormat->FormatSize >= sizeof(KSDATAFORMAT_WAVEFORMATEX))
        {
            PWAVEFORMATEX wfx = &((PKSDATAFORMAT_WAVEFORMATEX)DataFormat)->WaveFormatEx;
            m_SampleRate = wfx->nSamplesPerSec ? wfx->nSamplesPerSec : 48000;
            m_BlockAlign = wfx->nBlockAlign ? wfx->nBlockAlign : 4;
        }
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(NTSTATUS) SetState(_In_ KSSTATE State)
    {
        m_State = State;
        if (State == KSSTATE_RUN) {
            if (m_DevCtx != NULL) {
                (VOID)L4ncAvdtpStartStream(m_DevCtx);
            }
            LARGE_INTEGER due;
            due.QuadPart = -(LONGLONG)L4NC_PUMP_PERIOD_MS * 10000LL;
            KeSetTimerEx(&m_PumpTimer, due, L4NC_PUMP_PERIOD_MS, &m_PumpDpc);
        } else {
            KeCancelTimer(&m_PumpTimer);
            if (m_DevCtx != NULL && (State == KSSTATE_PAUSE || State == KSSTATE_STOP)) {
                (VOID)L4ncAvdtpSuspendStream(m_DevCtx);
            }
        }
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(NTSTATUS) GetPosition(_Out_ PKSAUDIO_POSITION Position)
    {
        Position->PlayOffset = m_PlayPos;
        Position->WriteOffset = m_PlayPos;
        return STATUS_SUCCESS;
    }
};

STDMETHODIMP CL4ncWaveRTStream::NonDelegatingQueryInterface(
    _In_ REFIID Interface,
    _COM_Outptr_ PVOID* Object
)
{
    if (IsEqualGUIDAligned(Interface, IID_IUnknown)) {
        *Object = (PVOID)(PUNKNOWN)this;
    } else if (IsEqualGUIDAligned(Interface, IID_IMiniportWaveRTStream)) {
        *Object = (PVOID)(PMINIPORTWAVERTSTREAM)this;
    } else {
        *Object = NULL;
        return STATUS_INVALID_PARAMETER;
    }
    ((PUNKNOWN)*Object)->AddRef();
    return STATUS_SUCCESS;
}

/* =========================================================================
 * WaveRT Miniport (IMiniportWaveRT)
 * ========================================================================= */
class CL4ncMiniportWaveRT :
    public IMiniportWaveRT,
    public CUnknown
{
private:
    PL4NC_DEVICE_CONTEXT m_DevCtx;
    PPORTWAVERT          m_Port;

public:
    DECLARE_STD_UNKNOWN();

    CL4ncMiniportWaveRT(_In_opt_ PUNKNOWN OuterUnknown)
        : CUnknown(OuterUnknown), m_DevCtx(NULL), m_Port(NULL) {}

    ~CL4ncMiniportWaveRT()
    {
        if (m_Port != NULL) {
            m_Port->Release();
            m_Port = NULL;
        }
    }

    STDMETHODIMP_(NTSTATUS) Init(
        _In_ PUNKNOWN UnknownAdapter,
        _In_ PRESOURCELIST ResourceList,
        _In_ PPORTWAVERT Port
    )
    {
        UNREFERENCED_PARAMETER(UnknownAdapter);
        UNREFERENCED_PARAMETER(ResourceList);
        m_DevCtx = g_L4ncActiveDevice;
        m_Port = Port;
        m_Port->AddRef();
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(NTSTATUS) GetDescription(_Out_ PPCFILTER_DESCRIPTOR* Description)
    {
        *Description = &g_WaveFilterDesc;
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(NTSTATUS) DataRangeIntersection(
        _In_ ULONG PinId,
        _In_ PKSDATARANGE ClientDataRange,
        _In_ PKSDATARANGE MyDataRange,
        _In_ ULONG OutputBufferLength,
        _Out_writes_bytes_to_opt_(OutputBufferLength, *ResultantFormatLength) PVOID ResultantFormat,
        _Out_ PULONG ResultantFormatLength
    )
    {
        UNREFERENCED_PARAMETER(PinId);
        UNREFERENCED_PARAMETER(ClientDataRange);
        UNREFERENCED_PARAMETER(MyDataRange);
        UNREFERENCED_PARAMETER(OutputBufferLength);
        UNREFERENCED_PARAMETER(ResultantFormat);
        UNREFERENCED_PARAMETER(ResultantFormatLength);
        return STATUS_NOT_IMPLEMENTED; /* PortCls default intersection handles PCM cleanly */
    }

    STDMETHODIMP_(NTSTATUS) GetDeviceDescription(_Out_ PDEVICE_DESCRIPTION DeviceDescription)
    {
        RtlZeroMemory(DeviceDescription, sizeof(*DeviceDescription));
        DeviceDescription->Version = DEVICE_DESCRIPTION_VERSION;
        DeviceDescription->Master = TRUE;
        DeviceDescription->ScatterGather = TRUE;
        DeviceDescription->Dma32BitAddresses = TRUE;
        DeviceDescription->InterfaceType = Internal;
        DeviceDescription->MaximumLength = 0x10000;
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(NTSTATUS) NewStream(
        _Out_ PMINIPORTWAVERTSTREAM* Stream,
        _In_ PPORTWAVERTSTREAM PortStream,
        _In_ ULONG Pin,
        _In_ BOOLEAN Capture,
        _In_ PKSDATAFORMAT DataFormat
    )
    {
        UNREFERENCED_PARAMETER(Pin);
        if (Capture) {
            return STATUS_NOT_SUPPORTED;
        }
        CL4ncWaveRTStream* s = new (NonPagedPoolNx, L4NC_AUDIO_TAG) CL4ncWaveRTStream(NULL);
        if (s == NULL) {
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        NTSTATUS st = s->Init(m_DevCtx, PortStream, DataFormat);
        if (!NT_SUCCESS(st)) {
            s->Release();
            return st;
        }
        *Stream = s;
        return STATUS_SUCCESS;
    }
};

STDMETHODIMP CL4ncMiniportWaveRT::NonDelegatingQueryInterface(
    _In_ REFIID Interface,
    _COM_Outptr_ PVOID* Object
)
{
    if (IsEqualGUIDAligned(Interface, IID_IUnknown)) {
        *Object = (PVOID)(PUNKNOWN)this;
    } else if (IsEqualGUIDAligned(Interface, IID_IMiniport)) {
        *Object = (PVOID)(PMINIPORT)this;
    } else if (IsEqualGUIDAligned(Interface, IID_IMiniportWaveRT)) {
        *Object = (PVOID)(PMINIPORTWAVERT)this;
    } else {
        *Object = NULL;
        return STATUS_INVALID_PARAMETER;
    }
    ((PUNKNOWN)*Object)->AddRef();
    return STATUS_SUCCESS;
}

/* =========================================================================
 * Topology Miniport (IMiniportTopology)
 * ========================================================================= */
class CL4ncMiniportTopology :
    public IMiniportTopology,
    public CUnknown
{
public:
    DECLARE_STD_UNKNOWN();

    CL4ncMiniportTopology(_In_opt_ PUNKNOWN OuterUnknown) : CUnknown(OuterUnknown) {}
    ~CL4ncMiniportTopology() {}

    STDMETHODIMP_(NTSTATUS) Init(
        _In_ PUNKNOWN UnknownAdapter,
        _In_ PRESOURCELIST ResourceList,
        _In_ PPORTTOPOLOGY Port
    )
    {
        UNREFERENCED_PARAMETER(UnknownAdapter);
        UNREFERENCED_PARAMETER(ResourceList);
        UNREFERENCED_PARAMETER(Port);
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(NTSTATUS) GetDescription(_Out_ PPCFILTER_DESCRIPTOR* Description)
    {
        *Description = &g_TopoFilterDesc;
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(NTSTATUS) DataRangeIntersection(
        _In_ ULONG PinId,
        _In_ PKSDATARANGE ClientDataRange,
        _In_ PKSDATARANGE MyDataRange,
        _In_ ULONG OutputBufferLength,
        _Out_writes_bytes_to_opt_(OutputBufferLength, *ResultantFormatLength) PVOID ResultantFormat,
        _Out_ PULONG ResultantFormatLength
    )
    {
        UNREFERENCED_PARAMETER(PinId);
        UNREFERENCED_PARAMETER(ClientDataRange);
        UNREFERENCED_PARAMETER(MyDataRange);
        UNREFERENCED_PARAMETER(OutputBufferLength);
        UNREFERENCED_PARAMETER(ResultantFormat);
        UNREFERENCED_PARAMETER(ResultantFormatLength);
        return STATUS_NOT_IMPLEMENTED;
    }
};

STDMETHODIMP CL4ncMiniportTopology::NonDelegatingQueryInterface(
    _In_ REFIID Interface,
    _COM_Outptr_ PVOID* Object
)
{
    if (IsEqualGUIDAligned(Interface, IID_IUnknown)) {
        *Object = (PVOID)(PUNKNOWN)this;
    } else if (IsEqualGUIDAligned(Interface, IID_IMiniport)) {
        *Object = (PVOID)(PMINIPORT)this;
    } else if (IsEqualGUIDAligned(Interface, IID_IMiniportTopology)) {
        *Object = (PVOID)(PMINIPORTTOPOLOGY)this;
    } else {
        *Object = NULL;
        return STATUS_INVALID_PARAMETER;
    }
    ((PUNKNOWN)*Object)->AddRef();
    return STATUS_SUCCESS;
}

/* =========================================================================
 * PortCls Subdevice Registration Entrypoint (called from driver.c)
 * ========================================================================= */
extern "C" NTSTATUS
L4ncAudioRegisterSubdevices(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_ PL4NC_DEVICE_CONTEXT Ctx
)
{
    g_L4ncActiveDevice = Ctx;

    PPORT wavePort = NULL;
    PPORT topoPort = NULL;
    PRESOURCELIST emptyRes = NULL;

    NTSTATUS status = PcNewResourceList(&emptyRes, NULL, NonPagedPoolNx, NULL, NULL);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = PcNewPort(&wavePort, CLSID_PortWaveRT);
    if (!NT_SUCCESS(status)) {
        emptyRes->Release();
        return status;
    }

    CL4ncMiniportWaveRT* waveMini =
        new (NonPagedPoolNx, L4NC_AUDIO_TAG) CL4ncMiniportWaveRT(NULL);
    if (waveMini == NULL) {
        wavePort->Release();
        emptyRes->Release();
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    status = wavePort->Init(DeviceObject, Irp, (PUNKNOWN)waveMini, NULL, emptyRes);
    if (NT_SUCCESS(status)) {
        status = PcRegisterSubdevice(DeviceObject, L"WaveLdac", wavePort);
    }

    if (NT_SUCCESS(status)) {
        status = PcNewPort(&topoPort, CLSID_PortTopology);
        if (NT_SUCCESS(status)) {
            CL4ncMiniportTopology* topoMini =
                new (NonPagedPoolNx, L4NC_AUDIO_TAG) CL4ncMiniportTopology(NULL);
            if (topoMini != NULL) {
                status = topoPort->Init(DeviceObject, Irp, (PUNKNOWN)topoMini, NULL, emptyRes);
                if (NT_SUCCESS(status)) {
                    status = PcRegisterSubdevice(DeviceObject, L"TopologyLdac", topoPort);
                }
                if (NT_SUCCESS(status)) {
                    status = PcRegisterPhysicalConnection(
                        DeviceObject, wavePort, 1, topoPort, 0);
                }
                topoMini->Release();
            }
            topoPort->Release();
        }
    }

    waveMini->Release();
    wavePort->Release();
    emptyRes->Release();
    return status;
}
