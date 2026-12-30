/*---------------------------------------------------------------------------*\

  rade_internal.h

  The layout of the context behind rade_api.h's opaque struct rade, for the
  library and the in-tree tools that look inside it. Not installed: it pulls
  in the modem and ML headers, which need Opus's.

\*---------------------------------------------------------------------------*/

/*
  Copyright (C) 2024 David Rowe

  Redistribution and use in source and binary forms, with or without
  modification, are permitted provided that the following conditions
  are met:

  - Redistributions of source code must retain the above copyright
  notice, this list of conditions and the following disclaimer.

  - Redistributions in binary form must reproduce the above copyright
  notice, this list of conditions and the following disclaimer in the
  documentation and/or other materials provided with the distribution.

  THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
  ``AS IS'' AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
  LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
  A PARTICULAR PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL THE FOUNDATION OR
  CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
  EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
  PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
  PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF
  LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
  NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
  SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

*/

#ifndef __RADE_INTERNAL__
#define __RADE_INTERNAL__

#include "rade_api.h"

#include "rade_tx.h"
#include "rade_rx.h"
#include "rade_tx_v2.h"
#include "rade_rx_v2.h"

struct rade {
    int flags;
    int auxdata;
    int bottleneck;

    /* V1 state */
    rade_tx_state    tx;
    rade_rx_state    rx;

    /* V2 state */
    rade_tx_v2_state tx_v2;
    rade_rx_v2_state rx_v2;
};

#endif /* __RADE_INTERNAL__ */
