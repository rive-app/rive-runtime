// Stands in for SILK so libopus links without it. Our decoder refuses any
// packet that needs SILK before libopus sees it.
#include "API.h"

opus_int silk_Get_Decoder_Size(opus_int* decSizeBytes)
{
  *decSizeBytes = 0;
  return 0;
}

opus_int silk_ResetDecoder(void* decState)
{
  (void)decState;
  return 0;
}

opus_int silk_InitDecoder(void* decState)
{
  (void)decState;
  return 0;
}

opus_int silk_Decode(
    void* decState,
    silk_DecControlStruct* decControl,
    opus_int lostFlag,
    opus_int newPacketFlag,
    ec_dec* psRangeDec,
    opus_int16* samplesOut,
    opus_int32* nSamplesOut,
    int arch)
{
  (void)decState;
  (void)decControl;
  (void)lostFlag;
  (void)newPacketFlag;
  (void)psRangeDec;
  (void)samplesOut;
  (void)arch;
  *nSamplesOut = 0;
  return -1;
}
