/******************************************************************************
 *
 * Project:  GDAL Core
 * Purpose:  Band-algebra related methods of GDALRasterBand
 * Author:   Even Rouault <even dot rouault at spatialys dot com>
 *
 ******************************************************************************
 * Copyright (c) 2025-2026, Even Rouault <even dot rouault at spatialys dot com>
 *
 * SPDX-License-Identifier: MIT
 ****************************************************************************/

#include "cpl_port.h"
#include "cpl_error.h"
#include "gdal_rasterband.h"

#include <cmath>
#include <stdexcept>

/************************************************************************/
/*                      ThrowIfNotSameDimensions()                      */
/************************************************************************/

//! @cond Doxygen_Suppress
/* static */
void GDALRasterBand::ThrowIfNotSameDimensions(const GDALRasterBand &first,
                                              const GDALRasterBand &second)
{
    if (first.GetXSize() != second.GetXSize() ||
        first.GetYSize() != second.GetYSize())
    {
        throw std::runtime_error("Bands do not have the same dimensions");
    }
}

//! @endcond

/************************************************************************/
/*                       GDALRasterBandUnaryOp()                        */
/************************************************************************/

/** Apply a unary operation on this band.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * @since 3.12
 * @return a handle to free with GDALComputedRasterBandRelease(), or nullptr if error.
 */
GDALComputedRasterBandH
GDALRasterBandUnaryOp(GDALRasterBandH hBand,
                      GDALRasterAlgebraUnaryOperation eOp)
{
    VALIDATE_POINTER1(hBand, __func__, nullptr);
    GDALComputedRasterBand::Operation cppOp{};
    switch (eOp)
    {
        case GRAUO_LOGICAL_NOT:
            return new GDALComputedRasterBand(
                GDALComputedRasterBand::Operation::OP_NE,
                *(GDALRasterBand::FromHandle(hBand)), true);
        case GRAUO_ABS:
            cppOp = GDALComputedRasterBand::Operation::OP_ABS;
            break;
        case GRAUO_SQRT:
            cppOp = GDALComputedRasterBand::Operation::OP_SQRT;
            break;
        case GRAUO_LOG:
#ifndef HAVE_MUPARSER
            CPLError(CE_Failure, CPLE_NotSupported,
                     "log(band) not available on a GDAL build without "
                     "muparser");
            return nullptr;
#else
            cppOp = GDALComputedRasterBand::Operation::OP_LOG;
            break;
#endif
        case GRAUO_LOG10:
            cppOp = GDALComputedRasterBand::Operation::OP_LOG10;
            break;
    }
    return new GDALComputedRasterBand(cppOp,
                                      *(GDALRasterBand::FromHandle(hBand)));
}

/************************************************************************/
/*            ConvertGDALRasterAlgebraBinaryOperationToCpp()            */
/************************************************************************/

static GDALComputedRasterBand::Operation
ConvertGDALRasterAlgebraBinaryOperationToCpp(
    GDALRasterAlgebraBinaryOperation eOp)
{
    switch (eOp)
    {
        case GRABO_ADD:
            return GDALComputedRasterBand::Operation::OP_ADD;
        case GRABO_SUB:
            return GDALComputedRasterBand::Operation::OP_SUBTRACT;
        case GRABO_MUL:
            return GDALComputedRasterBand::Operation::OP_MULTIPLY;
        case GRABO_DIV:
            return GDALComputedRasterBand::Operation::OP_DIVIDE;
        case GRABO_GT:
            return GDALComputedRasterBand::Operation::OP_GT;
        case GRABO_GE:
            return GDALComputedRasterBand::Operation::OP_GE;
        case GRABO_LT:
            return GDALComputedRasterBand::Operation::OP_LT;
        case GRABO_LE:
            return GDALComputedRasterBand::Operation::OP_LE;
        case GRABO_EQ:
            return GDALComputedRasterBand::Operation::OP_EQ;
        case GRABO_NE:
            break;
        case GRABO_LOGICAL_AND:
            return GDALComputedRasterBand::Operation::OP_LOGICAL_AND;
        case GRABO_LOGICAL_OR:
            return GDALComputedRasterBand::Operation::OP_LOGICAL_OR;
        case GRABO_POW:
            return GDALComputedRasterBand::Operation::OP_POW;
    }
    return GDALComputedRasterBand::Operation::OP_NE;
}

/************************************************************************/
/*                     GDALRasterBandBinaryOpBand()                     */
/************************************************************************/

/** Apply a binary operation on this band with another one.
 *
 * e.g. GDALRasterBandBinaryOpBand(hBand1, GRABO_SUB, hBand2) performs
 * "hBand1 - hBand2".
 *
 * The resulting band is lazy evaluated. A reference is taken on both input
 * datasets.
 *
 * @since 3.12
 * @return a handle to free with GDALComputedRasterBandRelease(), or nullptr if error.
 */
GDALComputedRasterBandH
GDALRasterBandBinaryOpBand(GDALRasterBandH hBand,
                           GDALRasterAlgebraBinaryOperation eOp,
                           GDALRasterBandH hOtherBand)
{
    VALIDATE_POINTER1(hBand, __func__, nullptr);
    VALIDATE_POINTER1(hOtherBand, __func__, nullptr);
#ifndef HAVE_MUPARSER
    if (eOp >= GRABO_GT && eOp <= GRABO_NE)
    {
        CPLError(
            CE_Failure, CPLE_NotSupported,
            "Band comparison operators not available on a GDAL build without "
            "muparser");
        return nullptr;
    }
    else if (eOp == GRABO_POW)
    {
        CPLError(
            CE_Failure, CPLE_NotSupported,
            "pow(band, band) not available on a GDAL build without muparser");
        return nullptr;
    }
#endif
    auto &firstBand = *(GDALRasterBand::FromHandle(hBand));
    auto &secondBand = *(GDALRasterBand::FromHandle(hOtherBand));
    try
    {
        GDALRasterBand::ThrowIfNotSameDimensions(firstBand, secondBand);
    }
    catch (const std::exception &e)
    {
        CPLError(CE_Failure, CPLE_AppDefined, "%s", e.what());
        return nullptr;
    }
    return new GDALComputedRasterBand(
        ConvertGDALRasterAlgebraBinaryOperationToCpp(eOp), firstBand,
        secondBand);
}

/************************************************************************/
/*                    GDALRasterBandBinaryOpDouble()                    */
/************************************************************************/

/** Apply a binary operation on this band with a constant
 *
 * e.g. GDALRasterBandBinaryOpDouble(hBand, GRABO_SUB, constant) performs
 * "hBand - constant".
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * @since 3.12
 * @return a handle to free with GDALComputedRasterBandRelease(), or nullptr if error.
 */
GDALComputedRasterBandH
GDALRasterBandBinaryOpDouble(GDALRasterBandH hBand,
                             GDALRasterAlgebraBinaryOperation eOp,
                             double constant)
{
    VALIDATE_POINTER1(hBand, __func__, nullptr);
#ifndef HAVE_MUPARSER
    if (eOp >= GRABO_GT && eOp <= GRABO_NE)
    {
        CPLError(
            CE_Failure, CPLE_NotSupported,
            "Band comparison operators not available on a GDAL build without "
            "muparser");
        return nullptr;
    }
#endif
    return new GDALComputedRasterBand(
        ConvertGDALRasterAlgebraBinaryOperationToCpp(eOp),
        *(GDALRasterBand::FromHandle(hBand)), constant);
}

/************************************************************************/
/*                 GDALRasterBandBinaryOpDoubleToBand()                 */
/************************************************************************/

/** Apply a binary operation on the constant with this band
 *
 * e.g. GDALRasterBandBinaryOpDoubleToBand(constant, GRABO_SUB, hBand) performs
 * "constant - hBand".
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * @since 3.12
 * @return a handle to free with GDALComputedRasterBandRelease(), or nullptr if error.
 */
GDALComputedRasterBandH
GDALRasterBandBinaryOpDoubleToBand(double constant,
                                   GDALRasterAlgebraBinaryOperation eOp,
                                   GDALRasterBandH hBand)
{
    VALIDATE_POINTER1(hBand, __func__, nullptr);
#ifndef HAVE_MUPARSER
    if (eOp >= GRABO_GT && eOp <= GRABO_NE)
    {
        CPLError(
            CE_Failure, CPLE_NotSupported,
            "Band comparison operators not available on a GDAL build without "
            "muparser");
        return nullptr;
    }
#endif
    switch (eOp)
    {
        case GRABO_ADD:
        case GRABO_MUL:
        {
            return new GDALComputedRasterBand(
                ConvertGDALRasterAlgebraBinaryOperationToCpp(eOp),
                *(GDALRasterBand::FromHandle(hBand)), constant);
        }

        case GRABO_DIV:
        case GRABO_GT:
        case GRABO_GE:
        case GRABO_LT:
        case GRABO_LE:
        case GRABO_EQ:
        case GRABO_NE:
        case GRABO_LOGICAL_AND:
        case GRABO_LOGICAL_OR:
        case GRABO_POW:
        {
            return new GDALComputedRasterBand(
                ConvertGDALRasterAlgebraBinaryOperationToCpp(eOp), constant,
                *(GDALRasterBand::FromHandle(hBand)));
        }

        case GRABO_SUB:
        {
            break;
        }
    }

    return new GDALComputedRasterBand(
        GDALComputedRasterBand::Operation::OP_ADD,
        GDALComputedRasterBand(GDALComputedRasterBand::Operation::OP_MULTIPLY,
                               *(GDALRasterBand::FromHandle(hBand)), -1.0),
        constant);
}

/************************************************************************/
/*                             operator+()                              */
/************************************************************************/

/** Add this band with another one.
 *
 * The resulting band is lazy evaluated. A reference is taken on both input
 * datasets.
 *
 * @since 3.12
 * @throw std::runtime_error if both bands do not have the same dimensions.
 */
GDALComputedRasterBand
GDALRasterBand::operator+(const GDALRasterBand &other) const
{
    ThrowIfNotSameDimensions(*this, other);
    return GDALComputedRasterBand(GDALComputedRasterBand::Operation::OP_ADD,
                                  *this, other);
}

/************************************************************************/
/*                             operator+()                              */
/************************************************************************/

/** Add this band with a constant.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * @since 3.12
 */
GDALComputedRasterBand GDALRasterBand::operator+(double constant) const
{
    return GDALComputedRasterBand(GDALComputedRasterBand::Operation::OP_ADD,
                                  *this, constant);
}

/************************************************************************/
/*                             operator+()                              */
/************************************************************************/

/** Add a band with a constant.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * @since 3.12
 */
GDALComputedRasterBand operator+(double constant, const GDALRasterBand &other)
{
    return other + constant;
}

/************************************************************************/
/*                             operator-()                              */
/************************************************************************/

/** Return a band whose value is the opposite value of the band for each
 * pixel.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * @since 3.12
 */
GDALComputedRasterBand GDALRasterBand::operator-() const
{
    return 0 - *this;
}

/************************************************************************/
/*                             operator-()                              */
/************************************************************************/

/** Subtract this band with another one.
 *
 * The resulting band is lazy evaluated. A reference is taken on both input
 * datasets.
 *
 * @since 3.12
 * @throw std::runtime_error if both bands do not have the same dimensions.
 */
GDALComputedRasterBand
GDALRasterBand::operator-(const GDALRasterBand &other) const
{
    ThrowIfNotSameDimensions(*this, other);
    return GDALComputedRasterBand(
        GDALComputedRasterBand::Operation::OP_SUBTRACT, *this, other);
}

/************************************************************************/
/*                             operator-()                              */
/************************************************************************/

/** Subtract this band with a constant.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * @since 3.12
 */
GDALComputedRasterBand GDALRasterBand::operator-(double constant) const
{
    return GDALComputedRasterBand(
        GDALComputedRasterBand::Operation::OP_SUBTRACT, *this, constant);
}

/************************************************************************/
/*                             operator-()                              */
/************************************************************************/

/** Subtract a constant with a band.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * @since 3.12
 */
GDALComputedRasterBand operator-(double constant, const GDALRasterBand &other)
{
    return other * (-1.0) + constant;
}

/************************************************************************/
/*                             operator*()                              */
/************************************************************************/

/** Multiply this band with another one.
 *
 * The resulting band is lazy evaluated. A reference is taken on both input
 * datasets.
 *
 * @since 3.12
 * @throw std::runtime_error if both bands do not have the same dimensions.
 */
GDALComputedRasterBand
GDALRasterBand::operator*(const GDALRasterBand &other) const
{
    ThrowIfNotSameDimensions(*this, other);
    return GDALComputedRasterBand(
        GDALComputedRasterBand::Operation::OP_MULTIPLY, *this, other);
}

/************************************************************************/
/*                             operator*()                              */
/************************************************************************/

/** Multiply this band by a constant.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * @since 3.12
 */
GDALComputedRasterBand GDALRasterBand::operator*(double constant) const
{
    return GDALComputedRasterBand(
        GDALComputedRasterBand::Operation::OP_MULTIPLY, *this, constant);
}

/************************************************************************/
/*                             operator*()                              */
/************************************************************************/

/** Multiply a band with a constant.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * @since 3.12
 */
GDALComputedRasterBand operator*(double constant, const GDALRasterBand &other)
{
    return other * constant;
}

/************************************************************************/
/*                             operator/()                              */
/************************************************************************/

/** Divide this band with another one.
 *
 * The resulting band is lazy evaluated. A reference is taken on both input
 * datasets.
 *
 * @since 3.12
 * @throw std::runtime_error if both bands do not have the same dimensions.
 */
GDALComputedRasterBand
GDALRasterBand::operator/(const GDALRasterBand &other) const
{
    ThrowIfNotSameDimensions(*this, other);
    return GDALComputedRasterBand(GDALComputedRasterBand::Operation::OP_DIVIDE,
                                  *this, other);
}

/************************************************************************/
/*                             operator/()                              */
/************************************************************************/

/** Divide this band by a constant.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * @since 3.12
 */
GDALComputedRasterBand GDALRasterBand::operator/(double constant) const
{
    return GDALComputedRasterBand(GDALComputedRasterBand::Operation::OP_DIVIDE,
                                  *this, constant);
}

/************************************************************************/
/*                             operator/()                              */
/************************************************************************/

/** Divide a constant by a band.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * @since 3.12
 */
GDALComputedRasterBand operator/(double constant, const GDALRasterBand &other)
{
    return GDALComputedRasterBand(GDALComputedRasterBand::Operation::OP_DIVIDE,
                                  constant, other);
}

/************************************************************************/
/*                         ThrowIfNotMuparser()                         */
/************************************************************************/

#ifndef HAVE_MUPARSER
static GDALComputedRasterBand ThrowIfNotMuparser()
{
    throw std::runtime_error("Operator not available on a "
                             "GDAL build without muparser");
}
#endif

/************************************************************************/
/*                         CreateComputedBand()                         */
/************************************************************************/

static GDALComputedRasterBand
CreateComputedBand(GDALComputedRasterBand::Operation op,
                   const GDALRasterBand &bandA, const GDALRasterBand &bandB)
{
#ifndef HAVE_MUPARSER
    (void)op;
    (void)bandA;
    (void)bandB;
    return ThrowIfNotMuparser();
#else
    GDALRasterBand::ThrowIfNotSameDimensions(bandA, bandB);
    return GDALComputedRasterBand(op, bandA, bandB);
#endif
}

static GDALComputedRasterBand
CreateComputedBand(GDALComputedRasterBand::Operation op,
                   const GDALRasterBand &band, double constant)
{
#ifndef HAVE_MUPARSER
    (void)op;
    (void)band;
    (void)constant;
    return ThrowIfNotMuparser();
#else
    return GDALComputedRasterBand(op, band, constant);
#endif
}

static GDALComputedRasterBand
CreateComputedBand(GDALComputedRasterBand::Operation op, double constant,
                   const GDALRasterBand &band)
{
#ifndef HAVE_MUPARSER
    (void)op;
    (void)constant;
    (void)band;
    return ThrowIfNotMuparser();
#else
    return GDALComputedRasterBand(op, constant, band);
#endif
}

/************************************************************************/
/*                             operator>()                              */
/************************************************************************/

/** Return a band whose value is 1 if the pixel value of the left operand
 * is greater than the pixel value of the right operand.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * @since 3.12
 */
GDALComputedRasterBand
GDALRasterBand::operator>(const GDALRasterBand &other) const
{
    return CreateComputedBand(GDALComputedRasterBand::Operation::OP_GT, *this,
                              other);
}

/************************************************************************/
/*                             operator>()                              */
/************************************************************************/

/** Return a band whose value is 1 if the pixel value of the left operand
 * is greater than the constant.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * @since 3.12
 */
GDALComputedRasterBand GDALRasterBand::operator>(double constant) const
{
    return CreateComputedBand(GDALComputedRasterBand::Operation::OP_GT, *this,
                              constant);
}

/************************************************************************/
/*                             operator>()                              */
/************************************************************************/

/** Return a band whose value is 1 if the constant is greater than the pixel
 * value of the right operand.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * @since 3.12
 */
GDALComputedRasterBand operator>(double constant, const GDALRasterBand &other)
{
    return CreateComputedBand(GDALComputedRasterBand::Operation::OP_GT,
                              constant, other);
}

/************************************************************************/
/*                             operator>=()                             */
/************************************************************************/

/** Return a band whose value is 1 if the pixel value of the left operand
 * is greater or equal to the pixel value of the right operand.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * @since 3.12
 */
GDALComputedRasterBand
GDALRasterBand::operator>=(const GDALRasterBand &other) const
{
    return CreateComputedBand(GDALComputedRasterBand::Operation::OP_GE, *this,
                              other);
}

/************************************************************************/
/*                             operator>=()                             */
/************************************************************************/

/** Return a band whose value is 1 if the pixel value of the left operand
 * is greater or equal to the constant.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * @since 3.12
 */
GDALComputedRasterBand GDALRasterBand::operator>=(double constant) const
{
    return CreateComputedBand(GDALComputedRasterBand::Operation::OP_GE, *this,
                              constant);
}

/************************************************************************/
/*                             operator>=()                             */
/************************************************************************/

/** Return a band whose value is 1 if the constant is greater or equal to
 * the pixel value of the right operand.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * @since 3.12
 */
GDALComputedRasterBand operator>=(double constant, const GDALRasterBand &other)
{
    return CreateComputedBand(GDALComputedRasterBand::Operation::OP_GE,
                              constant, other);
}

/************************************************************************/
/*                             operator<()                              */
/************************************************************************/

/** Return a band whose value is 1 if the pixel value of the left operand
 * is lesser than the pixel value of the right operand.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * @since 3.12
 */
GDALComputedRasterBand
GDALRasterBand::operator<(const GDALRasterBand &other) const
{
    return CreateComputedBand(GDALComputedRasterBand::Operation::OP_LT, *this,
                              other);
}

/************************************************************************/
/*                             operator<()                              */
/************************************************************************/

/** Return a band whose value is 1 if the pixel value of the left operand
 * is lesser than the constant.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * @since 3.12
 */
GDALComputedRasterBand GDALRasterBand::operator<(double constant) const
{
    return CreateComputedBand(GDALComputedRasterBand::Operation::OP_LT, *this,
                              constant);
}

/************************************************************************/
/*                             operator<()                              */
/************************************************************************/

/** Return a band whose value is 1 if the constant is lesser than the pixel
 * value of the right operand.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * @since 3.12
 */
GDALComputedRasterBand operator<(double constant, const GDALRasterBand &other)
{
    return CreateComputedBand(GDALComputedRasterBand::Operation::OP_LT,
                              constant, other);
}

/************************************************************************/
/*                             operator<=()                             */
/************************************************************************/

/** Return a band whose value is 1 if the pixel value of the left operand
 * is lesser or equal to the pixel value of the right operand.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * @since 3.12
 */
GDALComputedRasterBand
GDALRasterBand::operator<=(const GDALRasterBand &other) const
{
    return CreateComputedBand(GDALComputedRasterBand::Operation::OP_LE, *this,
                              other);
}

/************************************************************************/
/*                             operator<=()                             */
/************************************************************************/

/** Return a band whose value is 1 if the pixel value of the left operand
 * is lesser or equal to the constant.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * @since 3.12
 */
GDALComputedRasterBand GDALRasterBand::operator<=(double constant) const
{
    return CreateComputedBand(GDALComputedRasterBand::Operation::OP_LE, *this,
                              constant);
}

/************************************************************************/
/*                             operator<=()                             */
/************************************************************************/

/** Return a band whose value is 1 if the constant is lesser or equal to
 * the pixel value of the right operand.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * @since 3.12
 */
GDALComputedRasterBand operator<=(double constant, const GDALRasterBand &other)
{
    return CreateComputedBand(GDALComputedRasterBand::Operation::OP_LE,
                              constant, other);
}

/************************************************************************/
/*                             operator==()                             */
/************************************************************************/

/** Return a band whose value is 1 if the pixel value of the left operand
 * is equal to the pixel value of the right operand.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * @since 3.12
 */
GDALComputedRasterBand
GDALRasterBand::operator==(const GDALRasterBand &other) const
{
    return CreateComputedBand(GDALComputedRasterBand::Operation::OP_EQ, *this,
                              other);
}

/************************************************************************/
/*                             operator==()                             */
/************************************************************************/

/** Return a band whose value is 1 if the pixel value of the left operand
 * is equal to the constant.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * @since 3.12
 */
GDALComputedRasterBand GDALRasterBand::operator==(double constant) const
{
    return CreateComputedBand(GDALComputedRasterBand::Operation::OP_EQ, *this,
                              constant);
}

/************************************************************************/
/*                             operator==()                             */
/************************************************************************/

/** Return a band whose value is 1 if the constant is equal to
 * the pixel value of the right operand.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * @since 3.12
 */
GDALComputedRasterBand operator==(double constant, const GDALRasterBand &other)
{
    return CreateComputedBand(GDALComputedRasterBand::Operation::OP_EQ,
                              constant, other);
}

/************************************************************************/
/*                             operator!=()                             */
/************************************************************************/

/** Return a band whose value is 1 if the pixel value of the left operand
 * is different from the pixel value of the right operand.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * @since 3.12
 */
GDALComputedRasterBand
GDALRasterBand::operator!=(const GDALRasterBand &other) const
{
    return CreateComputedBand(GDALComputedRasterBand::Operation::OP_NE, *this,
                              other);
}

/************************************************************************/
/*                             operator!=()                             */
/************************************************************************/

/** Return a band whose value is 1 if the pixel value of the left operand
 * is different from the constant.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * @since 3.12
 */
GDALComputedRasterBand GDALRasterBand::operator!=(double constant) const
{
    return CreateComputedBand(GDALComputedRasterBand::Operation::OP_NE, *this,
                              constant);
}

/************************************************************************/
/*                             operator!=()                             */
/************************************************************************/

/** Return a band whose value is 1 if the constant is different from
 * the pixel value of the right operand.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * @since 3.12
 */
GDALComputedRasterBand operator!=(double constant, const GDALRasterBand &other)
{
    return CreateComputedBand(GDALComputedRasterBand::Operation::OP_NE,
                              constant, other);
}

#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Weffc++"
#endif

/************************************************************************/
/*                             operator&&()                             */
/************************************************************************/

/** Return a band whose value is 1 if the pixel value of the left and right
 * operands is true.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * @since 3.12
 */
GDALComputedRasterBand
GDALRasterBand::operator&&(const GDALRasterBand &other) const
{
    return CreateComputedBand(GDALComputedRasterBand::Operation::OP_LOGICAL_AND,
                              *this, other);
}

/************************************************************************/
/*                             operator&&()                             */
/************************************************************************/

/** Return a band whose value is 1 if the pixel value of the left operand
 * is true, as well as the constant
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * @since 3.12
 */
GDALComputedRasterBand GDALRasterBand::operator&&(bool constant) const
{
    return CreateComputedBand(GDALComputedRasterBand::Operation::OP_LOGICAL_AND,
                              *this, constant);
}

/************************************************************************/
/*                             operator&&()                             */
/************************************************************************/

/** Return a band whose value is 1 if the constant is true, as well as
 * the pixel value of the right operand.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * @since 3.12
 */
GDALComputedRasterBand operator&&(bool constant, const GDALRasterBand &other)
{
    return CreateComputedBand(GDALComputedRasterBand::Operation::OP_LOGICAL_AND,
                              constant, other);
}

/************************************************************************/
/*                             operator||()                             */
/************************************************************************/

/** Return a band whose value is 1 if the pixel value of the left or right
 * operands is true.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * @since 3.12
 */
GDALComputedRasterBand
GDALRasterBand::operator||(const GDALRasterBand &other) const
{
    return CreateComputedBand(GDALComputedRasterBand::Operation::OP_LOGICAL_OR,
                              *this, other);
}

/************************************************************************/
/*                             operator||()                             */
/************************************************************************/

/** Return a band whose value is 1 if the pixel value of the left operand
 * is true, or if the constant is true
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * @since 3.12
 */
GDALComputedRasterBand GDALRasterBand::operator||(bool constant) const
{
    return CreateComputedBand(GDALComputedRasterBand::Operation::OP_LOGICAL_OR,
                              *this, constant);
}

/************************************************************************/
/*                             operator||()                             */
/************************************************************************/

/** Return a band whose value is 1 if the constant is true, or
 * the pixel value of the right operand is true
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * @since 3.12
 */
GDALComputedRasterBand operator||(bool constant, const GDALRasterBand &other)
{
    return CreateComputedBand(GDALComputedRasterBand::Operation::OP_LOGICAL_OR,
                              constant, other);
}

#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

/************************************************************************/
/*                             operator!()                              */
/************************************************************************/

/** Return a band whose value is the logical negation of the pixel value
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * @since 3.12
 */
GDALComputedRasterBand GDALRasterBand::operator!() const
{
    return GDALComputedRasterBand(GDALComputedRasterBand::Operation::OP_NE,
                                  *this, true);
}

namespace gdal
{

/************************************************************************/
/*                             IfThenElse()                             */
/************************************************************************/

/** Return a band whose value is thenBand if the corresponding pixel in condBand
 * is not zero, or the one from elseBand otherwise.
 *
 * Variants of this method exits where thenBand and/or elseBand can be double
 * values.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * datasets.
 *
 * This method is the same as the C function GDALRasterBandIfThenElse()
 *
 * @since 3.12
 */
GDALComputedRasterBand IfThenElse(const GDALRasterBand &condBand,
                                  const GDALRasterBand &thenBand,
                                  const GDALRasterBand &elseBand)
{
#ifndef HAVE_MUPARSER
    (void)condBand;
    (void)thenBand;
    (void)elseBand;
    return ThrowIfNotMuparser();
#else
    GDALRasterBand::ThrowIfNotSameDimensions(condBand, thenBand);
    GDALRasterBand::ThrowIfNotSameDimensions(condBand, elseBand);
    return GDALComputedRasterBand(
        GDALComputedRasterBand::Operation::OP_TERNARY,
        std::vector<const GDALRasterBand *>{&condBand, &thenBand, &elseBand});
#endif
}

//! @cond Doxygen_Suppress

/************************************************************************/
/*                             IfThenElse()                             */
/************************************************************************/

/** Return a band whose value is thenValue if the corresponding pixel in condBand
 * is not zero, or the one from elseBand otherwise.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * datasets.
 *
 * This method is the same as the C function GDALRasterBandIfThenElse(),
 * with thenBand = (condBand * 0) + thenValue
 *
 * @since 3.12
 */
GDALComputedRasterBand IfThenElse(const GDALRasterBand &condBand,
                                  double thenValue,
                                  const GDALRasterBand &elseBand)
{
#ifndef HAVE_MUPARSER
    (void)condBand;
    (void)thenValue;
    (void)elseBand;
    return ThrowIfNotMuparser();
#else
    GDALRasterBand::ThrowIfNotSameDimensions(condBand, elseBand);
    auto thenBand =
        (condBand * 0)
            .AsType(GDALDataTypeUnionWithValue(GDT_Unknown, thenValue, false)) +
        thenValue;
    return GDALComputedRasterBand(
        GDALComputedRasterBand::Operation::OP_TERNARY,
        std::vector<const GDALRasterBand *>{&condBand, &thenBand, &elseBand});
#endif
}

/************************************************************************/
/*                             IfThenElse()                             */
/************************************************************************/

/** Return a band whose value is thenBand if the corresponding pixel in condBand
 * is not zero, or the one from elseValue otherwise.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * datasets.
 *
 * This method is the same as the C function GDALRasterBandIfThenElse(),
 * with elseBand = (condBand * 0) + elseValue

 * @since 3.12
 */
GDALComputedRasterBand IfThenElse(const GDALRasterBand &condBand,
                                  const GDALRasterBand &thenBand,
                                  double elseValue)
{
#ifndef HAVE_MUPARSER
    (void)condBand;
    (void)thenBand;
    (void)elseValue;
    return ThrowIfNotMuparser();
#else
    GDALRasterBand::ThrowIfNotSameDimensions(condBand, thenBand);
    auto elseBand =
        (condBand * 0)
            .AsType(GDALDataTypeUnionWithValue(GDT_Unknown, elseValue, false)) +
        elseValue;
    return GDALComputedRasterBand(
        GDALComputedRasterBand::Operation::OP_TERNARY,
        std::vector<const GDALRasterBand *>{&condBand, &thenBand, &elseBand});
#endif
}

/************************************************************************/
/*                             IfThenElse()                             */
/************************************************************************/

/** Return a band whose value is thenValue if the corresponding pixel in condBand
 * is not zero, or the one from elseValue otherwise.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * datasets.
 *
 * This method is the same as the C function GDALRasterBandIfThenElse(),
 * with thenBand = (condBand * 0) + thenValue and elseBand = (condBand * 0) + elseValue
 *
 * @since 3.12
 */
GDALComputedRasterBand IfThenElse(const GDALRasterBand &condBand,
                                  double thenValue, double elseValue)
{
#ifndef HAVE_MUPARSER
    (void)condBand;
    (void)thenValue;
    (void)elseValue;
    return ThrowIfNotMuparser();
#else
    auto thenBand =
        (condBand * 0)
            .AsType(GDALDataTypeUnionWithValue(GDT_Unknown, thenValue, false)) +
        thenValue;
    auto elseBand =
        (condBand * 0)
            .AsType(GDALDataTypeUnionWithValue(GDT_Unknown, elseValue, false)) +
        elseValue;
    return GDALComputedRasterBand(
        GDALComputedRasterBand::Operation::OP_TERNARY,
        std::vector<const GDALRasterBand *>{&condBand, &thenBand, &elseBand});
#endif
}

//! @endcond

}  // namespace gdal

/************************************************************************/
/*                      GDALRasterBandIfThenElse()                      */
/************************************************************************/

/** Return a band whose value is hThenBand if the corresponding pixel in hCondBand
 * is not zero, or the one from hElseBand otherwise.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * datasets.
 *
 * This function is the same as the C++ method gdal::IfThenElse()
 *
 * @since 3.12
 */
GDALComputedRasterBandH GDALRasterBandIfThenElse(GDALRasterBandH hCondBand,
                                                 GDALRasterBandH hThenBand,
                                                 GDALRasterBandH hElseBand)
{
    VALIDATE_POINTER1(hCondBand, __func__, nullptr);
    VALIDATE_POINTER1(hThenBand, __func__, nullptr);
    VALIDATE_POINTER1(hElseBand, __func__, nullptr);
#ifndef HAVE_MUPARSER
    CPLError(CE_Failure, CPLE_NotSupported,
             "Band comparison operators not available on a GDAL build without "
             "muparser");
    return nullptr;
#else

    auto &condBand = *(GDALRasterBand::FromHandle(hCondBand));
    auto &thenBand = *(GDALRasterBand::FromHandle(hThenBand));
    auto &elseBand = *(GDALRasterBand::FromHandle(hElseBand));
    try
    {
        GDALRasterBand::ThrowIfNotSameDimensions(condBand, thenBand);
        GDALRasterBand::ThrowIfNotSameDimensions(condBand, elseBand);
    }
    catch (const std::exception &e)
    {
        CPLError(CE_Failure, CPLE_AppDefined, "%s", e.what());
        return nullptr;
    }
    return new GDALComputedRasterBand(
        GDALComputedRasterBand::Operation::OP_TERNARY,
        std::vector<const GDALRasterBand *>{&condBand, &thenBand, &elseBand});
#endif
}

/************************************************************************/
/*                       GDALRasterBand::AsType()                       */
/************************************************************************/

/** Cast this band to another type.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * This method is the same as the C function GDALRasterBandAsDataType()
 *
 * @since 3.12
 */
GDALComputedRasterBand GDALRasterBand::AsType(GDALDataType dt) const
{
    if (dt == GDT_Unknown)
    {
        throw std::runtime_error("AsType(GDT_Unknown) is not supported");
    }
    return GDALComputedRasterBand(GDALComputedRasterBand::Operation::OP_CAST,
                                  *this, dt);
}

/************************************************************************/
/*                      GDALRasterBandAsDataType()                      */
/************************************************************************/

/** Cast this band to another type.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * This function is the same as the C++ method GDALRasterBand::AsType()
 *
 * @since 3.12
 * @return a handle to free with GDALComputedRasterBandRelease(), or nullptr if error.
 */
GDALComputedRasterBandH GDALRasterBandAsDataType(GDALRasterBandH hBand,
                                                 GDALDataType eDT)
{
    VALIDATE_POINTER1(hBand, __func__, nullptr);
    if (eDT == GDT_Unknown)
    {
        CPLError(CE_Failure, CPLE_NotSupported,
                 "GDALRasterBandAsDataType(GDT_Unknown) not supported");
        return nullptr;
    }
    return new GDALComputedRasterBand(
        GDALComputedRasterBand::Operation::OP_CAST,
        *(GDALRasterBand::FromHandle(hBand)), eDT);
}

/************************************************************************/
/*                           GetBandVector()                            */
/************************************************************************/

static std::vector<const GDALRasterBand *>
GetBandVector(size_t nBandCount, GDALRasterBandH *pahBands)
{
    std::vector<const GDALRasterBand *> bands;
    for (size_t i = 0; i < nBandCount; ++i)
    {
        if (i > 0)
        {
            GDALRasterBand::ThrowIfNotSameDimensions(
                *(GDALRasterBand::FromHandle(pahBands[0])),
                *(GDALRasterBand::FromHandle(pahBands[i])));
        }
        bands.push_back(GDALRasterBand::FromHandle(pahBands[i]));
    }
    return bands;
}

/************************************************************************/
/*                       GDALOperationOnNBands()                        */
/************************************************************************/

static GDALComputedRasterBandH
GDALOperationOnNBands(GDALComputedRasterBand::Operation op, size_t nBandCount,
                      GDALRasterBandH *pahBands)
{
    VALIDATE_POINTER1(pahBands, __func__, nullptr);
    if (nBandCount == 0)
    {
        CPLError(CE_Failure, CPLE_AppDefined,
                 "At least one band should be passed");
        return nullptr;
    }

    std::vector<const GDALRasterBand *> bands;
    try
    {
        bands = GetBandVector(nBandCount, pahBands);
    }
    catch (const std::exception &e)
    {
        CPLError(CE_Failure, CPLE_AppDefined, "%s", e.what());
        return nullptr;
    }
    return GDALRasterBand::ToHandle(new GDALComputedRasterBand(op, bands));
}

/************************************************************************/
/*                        GDALMaximumOfNBands()                         */
/************************************************************************/

/** Return a band whose each pixel value is the maximum of the corresponding
 * pixel values in the input bands.
 *
 * The resulting band is lazy evaluated. A reference is taken on input
 * datasets.
 *
 * This function is the same as the C ++ method gdal::max()
 *
 * @since 3.12
 * @return a handle to free with GDALComputedRasterBandRelease(), or nullptr if error.
 */
GDALComputedRasterBandH GDALMaximumOfNBands(size_t nBandCount,
                                            GDALRasterBandH *pahBands)
{
    return GDALOperationOnNBands(GDALComputedRasterBand::Operation::OP_MAX,
                                 nBandCount, pahBands);
}

/************************************************************************/
/*                             gdal::max()                              */
/************************************************************************/

namespace gdal
{
/** Return a band whose each pixel value is the maximum of the corresponding
 * pixel values in the inputs (bands or constants)
 *
 * The resulting band is lazy evaluated. A reference is taken on input
 * datasets.
 *
 * Two or more bands can be passed.
 *
 * This method is the same as the C function GDALMaximumOfNBands()
 *
 * @since 3.12
 * @throw std::runtime_error if bands do not have the same dimensions.
 */
GDALComputedRasterBand max(const GDALRasterBand &first,
                           const GDALRasterBand &second)
{
    GDALRasterBand::ThrowIfNotSameDimensions(first, second);
    return GDALComputedRasterBand(GDALComputedRasterBand::Operation::OP_MAX,
                                  first, second);
}
}  // namespace gdal

/************************************************************************/
/*                     GDALRasterBandMaxConstant()                      */
/************************************************************************/

/** Return a band whose each pixel value is the maximum of the corresponding
 * pixel values in the input band and the constant.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * This function is the same as the C ++ method gdal::max()
 *
 * @since 3.12
 * @return a handle to free with GDALComputedRasterBandRelease(), or nullptr if error.
 */
GDALComputedRasterBandH GDALRasterBandMaxConstant(GDALRasterBandH hBand,
                                                  double dfConstant)
{
    return GDALRasterBand::ToHandle(new GDALComputedRasterBand(
        GDALComputedRasterBand::Operation::OP_MAX,
        std::vector<const GDALRasterBand *>{GDALRasterBand::FromHandle(hBand)},
        dfConstant));
}

/************************************************************************/
/*                        GDALMinimumOfNBands()                         */
/************************************************************************/

/** Return a band whose each pixel value is the minimum of the corresponding
 * pixel values in the input bands.
 *
 * The resulting band is lazy evaluated. A reference is taken on input
 * datasets.
 *
 * This function is the same as the C ++ method gdal::min()
 *
 * @since 3.12
 * @return a handle to free with GDALComputedRasterBandRelease(), or nullptr if error.
 */
GDALComputedRasterBandH GDALMinimumOfNBands(size_t nBandCount,
                                            GDALRasterBandH *pahBands)
{
    return GDALOperationOnNBands(GDALComputedRasterBand::Operation::OP_MIN,
                                 nBandCount, pahBands);
}

/************************************************************************/
/*                             gdal::min()                              */
/************************************************************************/

namespace gdal
{
/** Return a band whose each pixel value is the minimum of the corresponding
 * pixel values in the inputs (bands or constants)
 *
 * The resulting band is lazy evaluated. A reference is taken on input
 * datasets.
 *
 * Two or more bands can be passed.
 *
 * This method is the same as the C function GDALMinimumOfNBands()
 *
 * @since 3.12
 * @throw std::runtime_error if bands do not have the same dimensions.
 */
GDALComputedRasterBand min(const GDALRasterBand &first,
                           const GDALRasterBand &second)
{
    GDALRasterBand::ThrowIfNotSameDimensions(first, second);
    return GDALComputedRasterBand(GDALComputedRasterBand::Operation::OP_MIN,
                                  first, second);
}
}  // namespace gdal

/************************************************************************/
/*                     GDALRasterBandMinConstant()                      */
/************************************************************************/

/** Return a band whose each pixel value is the minimum of the corresponding
 * pixel values in the input band and the constant.
 *
 * The resulting band is lazy evaluated. A reference is taken on the input
 * dataset.
 *
 * This function is the same as the C ++ method gdal::min()
 *
 * @since 3.12
 * @return a handle to free with GDALComputedRasterBandRelease(), or nullptr if error.
 */
GDALComputedRasterBandH GDALRasterBandMinConstant(GDALRasterBandH hBand,
                                                  double dfConstant)
{
    return GDALRasterBand::ToHandle(new GDALComputedRasterBand(
        GDALComputedRasterBand::Operation::OP_MIN,
        std::vector<const GDALRasterBand *>{GDALRasterBand::FromHandle(hBand)},
        dfConstant));
}

/************************************************************************/
/*                          GDALMeanOfNBands()                          */
/************************************************************************/

/** Return a band whose each pixel value is the arithmetic mean of the
 * corresponding pixel values in the input bands.
 *
 * The resulting band is lazy evaluated. A reference is taken on input
 * datasets.
 *
 * This function is the same as the C ++ method gdal::mean()
 *
 * @since 3.12
 * @return a handle to free with GDALComputedRasterBandRelease(), or nullptr if error.
 */
GDALComputedRasterBandH GDALMeanOfNBands(size_t nBandCount,
                                         GDALRasterBandH *pahBands)
{
    return GDALOperationOnNBands(GDALComputedRasterBand::Operation::OP_MEAN,
                                 nBandCount, pahBands);
}

/************************************************************************/
/*                             gdal::mean()                             */
/************************************************************************/

namespace gdal
{

/** Return a band whose each pixel value is the arithmetic mean of the
 * corresponding pixel values in the input bands.
 *
 * The resulting band is lazy evaluated. A reference is taken on input
 * datasets.
 *
 * Two or more bands can be passed.
 *
 * This method is the same as the C function GDALMeanOfNBands()
 *
 * @since 3.12
 * @throw std::runtime_error if bands do not have the same dimensions.
 */
GDALComputedRasterBand mean(const GDALRasterBand &first,
                            const GDALRasterBand &second)
{
    GDALRasterBand::ThrowIfNotSameDimensions(first, second);
    return GDALComputedRasterBand(GDALComputedRasterBand::Operation::OP_MEAN,
                                  first, second);
}
}  // namespace gdal

/************************************************************************/
/*                             gdal::abs()                              */
/************************************************************************/

namespace gdal
{

/** Return a band whose each pixel value is the absolute value (or module
 * for complex data type) of the corresponding pixel value in the input band.
 *
 * The resulting band is lazy evaluated. A reference is taken on input
 * datasets.
 *
 * @since 3.12
 */
GDALComputedRasterBand abs(const GDALRasterBand &band)
{
    return GDALComputedRasterBand(GDALComputedRasterBand::Operation::OP_ABS,
                                  band);
}
}  // namespace gdal

/************************************************************************/
/*                             gdal::fabs()                             */
/************************************************************************/

namespace gdal
{

/** Return a band whose each pixel value is the absolute value (or module
 * for complex data type) of the corresponding pixel value in the input band.
 *
 * The resulting band is lazy evaluated. A reference is taken on input
 * datasets.
 *
 * @since 3.12
 */
GDALComputedRasterBand fabs(const GDALRasterBand &band)
{
    return GDALComputedRasterBand(GDALComputedRasterBand::Operation::OP_ABS,
                                  band);
}
}  // namespace gdal

/************************************************************************/
/*                             gdal::sqrt()                             */
/************************************************************************/

namespace gdal
{

/** Return a band whose each pixel value is the square root of the
 * corresponding pixel value in the input band.
 *
 * The resulting band is lazy evaluated. A reference is taken on input
 * datasets.
 *
 * @since 3.12
 */
GDALComputedRasterBand sqrt(const GDALRasterBand &band)
{
    return GDALComputedRasterBand(GDALComputedRasterBand::Operation::OP_SQRT,
                                  band);
}
}  // namespace gdal

/************************************************************************/
/*                             gdal::log()                              */
/************************************************************************/

namespace gdal
{

/** Return a band whose each pixel value is the natural logarithm of the
 * corresponding pixel value in the input band.
 *
 * The resulting band is lazy evaluated. A reference is taken on input
 * datasets.
 *
 * @since 3.12
 */
GDALComputedRasterBand log(const GDALRasterBand &band)
{
#ifndef HAVE_MUPARSER
    (void)band;
    return ThrowIfNotMuparser();
#else
    return GDALComputedRasterBand(GDALComputedRasterBand::Operation::OP_LOG,
                                  band);
#endif
}
}  // namespace gdal

/************************************************************************/
/*                            gdal::log10()                             */
/************************************************************************/

namespace gdal
{

/** Return a band whose each pixel value is the logarithm base 10 of the
 * corresponding pixel value in the input band.
 *
 * The resulting band is lazy evaluated. A reference is taken on input
 * datasets.
 *
 * @since 3.12
 */
GDALComputedRasterBand log10(const GDALRasterBand &band)
{
    return GDALComputedRasterBand(GDALComputedRasterBand::Operation::OP_LOG10,
                                  band);
}
}  // namespace gdal

/************************************************************************/
/*                             gdal::pow()                              */
/************************************************************************/

namespace gdal
{

#ifndef DOXYGEN_SKIP
/** Return a band whose each pixel value is the constant raised to the power of
 * the corresponding pixel value in the input band.
 *
 * The resulting band is lazy evaluated. A reference is taken on input
 * datasets.
 *
 * @since 3.12
 */
GDALComputedRasterBand pow(double constant, const GDALRasterBand &band)
{
    return GDALComputedRasterBand(GDALComputedRasterBand::Operation::OP_POW,
                                  constant, band);
}
#endif

}  // namespace gdal

/************************************************************************/
/*                             gdal::pow()                              */
/************************************************************************/

namespace gdal
{

/** Return a band whose each pixel value is the corresponding pixel value
 * in the input band raised to the power of the constant.
 *
 * The resulting band is lazy evaluated. A reference is taken on input
 * datasets.
 *
 * @since 3.12
 */
GDALComputedRasterBand pow(const GDALRasterBand &band, double constant)
{
    return GDALComputedRasterBand(GDALComputedRasterBand::Operation::OP_POW,
                                  band, constant);
}
}  // namespace gdal

/************************************************************************/
/*                             gdal::pow()                              */
/************************************************************************/

namespace gdal
{

#ifndef DOXYGEN_SKIP
/** Return a band whose each pixel value is the corresponding pixel value
 * in the input band1 raised to the power of the corresponding pixel value
 * in the input band2
 *
 * The resulting band is lazy evaluated. A reference is taken on input
 * datasets.
 *
 * @since 3.12
 * @throw std::runtime_error if bands do not have the same dimensions.
 */
GDALComputedRasterBand pow(const GDALRasterBand &band1,
                           const GDALRasterBand &band2)
{
#ifndef HAVE_MUPARSER
    (void)band1;
    (void)band2;
    return ThrowIfNotMuparser();
#else
    GDALRasterBand::ThrowIfNotSameDimensions(band1, band2);
    return GDALComputedRasterBand(GDALComputedRasterBand::Operation::OP_POW,
                                  band1, band2);
#endif
}
#endif
}  // namespace gdal
