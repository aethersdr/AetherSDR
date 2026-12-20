///*!   \file gmsk_modem.c
// *    \date 02-JUN-2015
// *    \author Ed Gonzalez KG5FBT
// */

/* *****************************************************************************
 *
 *  Copyright (C) 2012-2014 FlexRadio Systems.
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, either version 3 of the License, or
 *  (at your option) any later version.
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 *  GNU General Public License for more details.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <http://www.gnu.org/licenses/>.
 *
 *  Contact Information:
 *  email: gpl<at>flexradiosystems.com
 *  Mail:  FlexRadio Systems, Suite 1-150, 4616 W. Howard LN, Austin, TX 78728
 *
 * ************************************************************************** */

#include <string.h>

#include "common.h"
#include "gmsk_modem.h"

/* Filters */

static float gmsk_FilterProcessSingle( FIR_FILTER filter, float val ) {
    if ( filter == NULL ) {
        output( ANSI_RED "NULL FIlter object\n"ANSI_WHITE ) ;
        return val;
    }

    float * ptr = filter->buffer + filter->pointer++;

    *ptr = val;

    float * a = ptr - filter->length + 1U;
    float * b = filter->taps;

    float out = 0.0F;
    uint32 i = 0;

    for ( i = 0U; i < filter->length; i++ )
        out += ( *a++ ) * ( *b++ );

    if ( filter->pointer == filter->buf_len ) {
        memcpy( filter->buffer, filter->buffer + filter->buf_len - filter->length, filter->length * sizeof( float ) );
        filter->pointer = filter->length;
    }

    return out;
}

/* Demod Section */

#define PLLMAX  0x10000U
#define PLLINC      ( PLLMAX / GMSK_SAMPLES_PER_SYMBOL)
#define INC  32U

enum DEMOD_STATE gmsk_decode( GMSK_DEMOD demod, float val ) {
    enum DEMOD_STATE state = DEMOD_UNKNOWN;

    /* FIlter process */
    float out = val;//gmsk_FilterProcessSingle(demod->filter, val);

    BOOL bit = out > 0.0F;

    if ( bit != demod->m_prev ) {
        if ( demod->m_pll < ( PLLMAX / 2U ) ) {
            demod->m_pll += PLLINC / INC;
        } else {
            demod->m_pll -= PLLINC / INC;
        }
    }

    demod->m_prev = bit;
    demod->m_pll += PLLINC;

    if ( demod->m_pll >= PLLMAX ) {
        if ( demod->m_invert )
            state = bit ? DEMOD_TRUE : DEMOD_FALSE;
        else
            state = bit ? DEMOD_FALSE : DEMOD_TRUE;

        demod->m_pll -= PLLMAX;
    }

    return state;
}

void gmskDemod_reset( GMSK_DEMOD demod ) {
    demod->m_pll  = 0U;
    demod->m_prev = FALSE;
}

/* Mod Section */


/*
 * Five-sample/symbol BT 0.35 Gaussian interpolation filter. The coefficients
 * are the Q15 gaussfir(0.35, 1, 5) reference used by the GPLv2-or-later MMDVM
 * D-STAR modem, converted to float. Its 24 kHz / 4.8 ksym/s operating point
 * matches the Flex waveform stream exactly.
 */
static const float MOD_COEFFS_TABLE[] = {
    0.0f,                    0.0f,                    0.0f,
    0.0f,                    1001.0f / 32768.0f,     3514.0f / 32768.0f,
    9333.0f / 32768.0f,     18751.0f / 32768.0f,    28499.0f / 32768.0f,
    32767.0f / 32768.0f,    28499.0f / 32768.0f,    18751.0f / 32768.0f,
    9333.0f / 32768.0f,     3514.0f / 32768.0f,     1001.0f / 32768.0f
};

enum { MOD_COEFFS_LENGTH = 15U };
static const float MOD_SYMBOL_LEVEL = 0.9f;

uint32 gmsk_encode( GMSK_MOD mod, BOOL bit, float * buffer, unsigned int length ) {

    if ( length != GMSK_SAMPLES_PER_SYMBOL ) {
        output( ANSI_RED "Length!= GMSK_SAMPLES_PER_SYMBOL" ANSI_WHITE );
    }

    if ( mod->m_invert ) {
        bit = !bit;
    }

    const float symbol = bit ? -MOD_SYMBOL_LEVEL : MOD_SYMBOL_LEVEL;
    uint32 i = 0U;

    for ( i = 0U; i < GMSK_SAMPLES_PER_SYMBOL; i++ ) {
        const float input = i == 0U ? symbol : 0.0f;
        buffer[i] = gmsk_FilterProcessSingle( mod->filter, input );
    }

    return GMSK_SAMPLES_PER_SYMBOL;
}

/* Init */

void gmsk_resetMODFilter( GMSK_MOD mod ) {
    if ( mod == NULL || mod->filter == NULL ) {
        return;
    }
    memset( mod->filter->buffer, 0, mod->filter->buf_len * sizeof( float ) );
    mod->filter->pointer = mod->filter->length;
}

static FIR_FILTER gmsk_createFilter( const float * taps, uint32 length ) {
    FIR_FILTER filter = ( FIR_FILTER ) safe_malloc( sizeof( fir_filter ) );
    memset( filter, 0, sizeof( fir_filter ) );

    filter->length = length;
    filter->buf_len = 20 * length;
    filter->taps = ( float * ) safe_malloc( length * sizeof( float ) );
    memcpy( filter->taps, taps, length * sizeof( float ) );

    filter->buffer = ( float * ) safe_malloc( filter->buf_len * sizeof( float ) );
    memset( filter->buffer, 0, filter->buf_len * sizeof( float ) );
    filter->pointer = length;

    return filter;
}

static void gmsk_destroyFilter( FIR_FILTER filter ) {
    if ( filter == NULL ) {
        output( ANSI_RED "NULL FIlter object\n"ANSI_WHITE ) ;
        return;
    }

    safe_free( filter->taps );
    safe_free( filter->buffer );
    safe_free( filter );

}

GMSK_DEMOD gmsk_createDemodulator( void ) {
    GMSK_DEMOD demod = ( GMSK_DEMOD ) safe_malloc( sizeof( gmsk_demod ) );
    memset( demod, 0, sizeof( gmsk_demod ) );
    demod->m_invert = FALSE;
    gmskDemod_reset( demod );

    return demod;
}

GMSK_MOD gmsk_createModulator( void ) {
    GMSK_MOD mod = ( GMSK_MOD ) safe_malloc( sizeof( gmsk_mod ) );
    memset( mod, 0, sizeof( gmsk_mod ) );
    mod->m_invert = FALSE;

    mod->filter = gmsk_createFilter( MOD_COEFFS_TABLE, MOD_COEFFS_LENGTH );

    return mod;
}

void gmsk_destroyDemodulator( GMSK_DEMOD demod ) {
    if ( demod == NULL ) {
        output( ANSI_RED "NULL GMSK_DEMOD\n" ANSI_WHITE );
        return;
    }

    safe_free( demod );
}

void gmsk_destroyModulator( GMSK_MOD mod ) {

    if ( mod == NULL ) {
        output( ANSI_RED "NULL GMSK_MOD\n" ANSI_WHITE );
        return;
    }

    gmsk_destroyFilter( mod->filter );
    safe_free( mod );

}
