/****
Copyright (c) 2018 Y Paritcher

This library is free software; you can redistribute it and/or modify it under the terms of the GNU Lesser GeneralPublic License as published by the Free Software Foundation; 
either version 2.1 of the License, or (at your option)any later version.

This library is distributed in the hope that it will be useful,but WITHOUT ANY WARRANTY; 
without even the impliedwarranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. 
See the GNU Lesser General Public License for more details. 
You should have received a copy of the GNU Lesser General Public License along with this library; 
if not, write tothe Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA, 
or connect to: http://www.gnu.org/licenses/old-licenses/lgpl-2.1.html
****/

/************
Implementation of sunrise and sunset methods to calculate astronomical times based on the NOAA algorithm.
This calculator is based on equations from http://www.srrb.noaa.gov/highlights/sunrise/sunrise.html and
https://github.com/KosherJava/zmanim/blob/master/src/net/sourceforge/zmanim/util/NOAACalculator.java
************/

#include <math.h>
#include "hebrewcalendar.h"
#include "NOAAcalculator.h"

const double refraction = 34 / 60.0;
const double solarradius = 16 / 60.0;
const double earthradius = 6356.9;

// Pebble's emery libm has a broken trig range-reducer (`__ieee754_rem_pio2`
// faults on any input outside [-π/4, π/4]). To stay off that code path we
// reduce the argument here and evaluate sin/cos via short Taylor polynomials
// that are valid on [-π/4, π/4]. Precision is well under 1e-10 — more than
// enough for sunrise/sunset to the second.

static double t_sin_small(double x) {
	double x2 = x*x;
	double r = 1.0 - x2 / 156.0;        // 12·13
	r = 1.0 - x2 / 110.0 * r;           // 10·11
	r = 1.0 - x2 /  72.0 * r;           //  8·9
	r = 1.0 - x2 /  42.0 * r;           //  6·7
	r = 1.0 - x2 /  20.0 * r;           //  4·5
	r = 1.0 - x2 /   6.0 * r;           //  2·3
	return x * r;
}

static double t_cos_small(double x) {
	double x2 = x*x;
	double r = 1.0 - x2 / 132.0;        // 11·12
	r = 1.0 - x2 /  90.0 * r;           //  9·10
	r = 1.0 - x2 /  56.0 * r;           //  7·8
	r = 1.0 - x2 /  30.0 * r;           //  5·6
	r = 1.0 - x2 /  12.0 * r;           //  3·4
	r = 1.0 - x2 /   2.0 * r;           //  1·2
	return r;
}

static double s_sin(double x) {
	const double TWO_PI = 6.283185307179586;
	const double PI    = 3.141592653589793;
	const double PI_2  = 1.5707963267948966;
	const double PI_4  = 0.7853981633974483;
	while (x >  PI) x -= TWO_PI;
	while (x < -PI) x += TWO_PI;
	int neg = 0;
	if (x < 0) { x = -x; neg = 1; }
	if (x > PI_2) x = PI - x;
	double r = (x <= PI_4) ? t_sin_small(x) : t_cos_small(PI_2 - x);
	return neg ? -r : r;
}

static double s_cos(double x) { return s_sin(x + 1.5707963267948966); }

static double s_tan(double x) {
	double c = s_cos(x);
	double s = s_sin(x);
	if (c == 0.0) return s >= 0 ? 1e300 : -1e300;
	return s / c;
}

static double s_asin(double x) {
	if (x >=  1.0) return  1.5707963267948966;
	if (x <= -1.0) return -1.5707963267948966;
	double theta = x;  // good initial guess for |x| not near 1
	for (int i = 0; i < 24; i++) {
		double s = s_sin(theta);
		double c = s_cos(theta);
		if (c == 0.0) break;
		double delta = (s - x) / c;
		theta -= delta;
		if (delta > -1e-12 && delta < 1e-12) break;
	}
	return theta;
}

static double s_acos(double x) { return 1.5707963267948966 - s_asin(x); }

double radToDeg(double angleRad)
{
	return (180.0 * angleRad / M_PI);
}

double degToRad(double angleDeg)
{
	return (M_PI * angleDeg / 180.0);
}

double calcTimeJulianCent(double jd)
{
	double jcent = (jd - 2451545.0)/36525.0;
	return jcent;
}

double calcJDFromJulianCent(double jcent)
{
	double JD = jcent * 36525.0 + 2451545.0;
	return JD;
}

double calcGeomMeanLongSun(double jcent)
{
	double gmls = 280.46646 + jcent * (36000.76983 + 0.0003032 * jcent);
	while(gmls > 360.0)
	{
		gmls -= 360.0;
	}
	while(gmls < 0.0)
	{
		gmls += 360.0;
	}
	return gmls;
}

double calcGeomMeanAnomalySun(double jcent)
{
	double gmas = 357.52911 + jcent * (35999.05029 - 0.0001537 * jcent);
	return gmas;
}

double calcEccentricityEarthOrbit(double jcent)
{
	double eeo = 0.016708634 - jcent * (0.000042037 + 0.0000001267 * jcent);
	return eeo;
}

double calcSunEqOfCenter(double jcent)
{
	double m = calcGeomMeanAnomalySun(jcent);

	double mrad = degToRad(m);
	double sinm = s_sin(mrad);
	double sin2m = s_sin(mrad+mrad);
	double sin3m = s_sin(mrad+mrad+mrad);

	double seoc = sinm * (1.914602 - jcent * (0.004817 + 0.000014 * jcent)) + sin2m * (0.019993 - 0.000101 * jcent) + sin3m * 0.000289;
	return seoc;
}

double calcSunTrueLong(double jcent)
{
	double gmls = calcGeomMeanLongSun(jcent);
	double seoc = calcSunEqOfCenter(jcent);

	double stl = gmls + seoc;
	return stl;
}

double calcSunApparentLong(double jcent)
{
	double stl = calcSunTrueLong(jcent);

	double omega = 125.04 - 1934.136 * jcent;
	double sal = stl - 0.00569 - 0.00478 * s_sin(degToRad(omega));
	return sal;
}

double calcMeanObliquityOfEcliptic(double jcent)
{
	double seconds = 21.448 - jcent*(46.8150 + jcent*(0.00059 - jcent*(0.001813)));
	double mooe = 23.0 + (26.0 + (seconds/60.0))/60.0;
	return mooe;
}

double calcObliquityCorrection(double jcent)
{
	double mooe = calcMeanObliquityOfEcliptic(jcent);

	double omega = 125.04 - 1934.136 * jcent;
	double oc = mooe + 0.00256 * s_cos(degToRad(omega));
	return oc;
}

double calcSunDeclination(double jcent)
{
	double oc = calcObliquityCorrection(jcent);
	double sal = calcSunApparentLong(jcent);

	double sint = s_sin(degToRad(oc)) * s_sin(degToRad(sal));
	double sd = radToDeg(s_asin(sint));
	return sd;
}

double calcEquationOfTime(double jcent)
{
	double oc = calcObliquityCorrection(jcent);
	double gmls = calcGeomMeanLongSun(jcent);
	double eeo = calcEccentricityEarthOrbit(jcent);
	double gmas = calcGeomMeanAnomalySun(jcent);

	double y = s_tan(degToRad(oc)/2.0);
	y *= y;

	double sin2gmls = s_sin(2.0 * degToRad(gmls));
	double singmas  = s_sin(degToRad(gmas));
	double cos2gmls = s_cos(2.0 * degToRad(gmls));
	double sin4gmls = s_sin(4.0 * degToRad(gmls));
	double sin2gmas = s_sin(2.0 * degToRad(gmas));

	double Etime = y * sin2gmls - 2.0 * eeo * singmas + 4.0 * eeo * y * singmas * cos2gmls
			- 0.5 * y * y * sin4gmls - 1.25 * eeo * eeo * sin2gmas;

	return radToDeg(Etime)*4.0;
}

double calcHourAngleSunrise(double lat, double solarDec, double zenith)
{
	double latRad = degToRad(lat);
	double sdRad  = degToRad(solarDec);

	double HA = (s_acos(s_cos(degToRad(zenith))/(s_cos(latRad)*s_cos(sdRad))-s_tan(latRad) * s_tan(sdRad)));

	return HA;
}

double calcHourAngleSunset(double lat, double solarDec, double zenith)
{
	double latRad = degToRad(lat);
	double sdRad  = degToRad(solarDec);

	double HA = (s_acos(s_cos(degToRad(zenith))/(s_cos(latRad)*s_cos(sdRad))-s_tan(latRad) * s_tan(sdRad)));

	return -HA;
}

double calcSolNoonUTC(double JD, double longitude)
{
	double jcent = calcTimeJulianCent(JD);

	double tnoon = calcTimeJulianCent(calcJDFromJulianCent(jcent) + longitude/360.0);
	double eqTime = calcEquationOfTime(tnoon);
	double solNoonUTC = 720 + (longitude * 4) - eqTime;

	double newt = calcTimeJulianCent(calcJDFromJulianCent(jcent) -0.5 + solNoonUTC/1440.0);

	eqTime = calcEquationOfTime(newt);
	solNoonUTC = 720 + (longitude * 4) - eqTime;

	return solNoonUTC;
}

double calcSunriseUTC(double JD, double latitude, double longitude, double zenith)
{
	double jcent = calcTimeJulianCent(JD);

	double noonmin = calcSolNoonUTC(JD, longitude);
	double tnoon = calcTimeJulianCent (JD+noonmin/1440.0);

	double eqTime = calcEquationOfTime(tnoon);
	double solarDec = calcSunDeclination(tnoon);
	double hourAngle = calcHourAngleSunrise(latitude, solarDec, zenith);

	double delta = longitude - radToDeg(hourAngle);
	double timeDiff = 4 * delta;
	double timeUTC = 720 + timeDiff - eqTime;

	double newt = calcTimeJulianCent(calcJDFromJulianCent(jcent) + timeUTC/1440.0);
	eqTime = calcEquationOfTime(newt);
	solarDec = calcSunDeclination(newt);
	hourAngle = calcHourAngleSunrise(latitude, solarDec, zenith);
	delta = longitude - radToDeg(hourAngle);
	timeDiff = 4 * delta;
	timeUTC = 720 + timeDiff - eqTime;

	return timeUTC;
}

double calcSunsetUTC(double JD, double latitude, double longitude, double zenith)
{
	double jcent = calcTimeJulianCent(JD);
	double noonmin = calcSolNoonUTC(JD, longitude);
	double tnoon = calcTimeJulianCent (JD+noonmin/1440.0);

	double eqTime = calcEquationOfTime(tnoon);
	double solarDec = calcSunDeclination(tnoon);
	double hourAngle = calcHourAngleSunset(latitude, solarDec, zenith);

	double delta = longitude - radToDeg(hourAngle);
	double timeDiff = 4 * delta;
	double timeUTC = 720 + timeDiff - eqTime;

	double newt = calcTimeJulianCent(calcJDFromJulianCent(jcent) + timeUTC/1440.0);
	eqTime = calcEquationOfTime(newt);
	solarDec = calcSunDeclination(newt);
	hourAngle = calcHourAngleSunset(latitude, solarDec, zenith);

	delta = longitude - radToDeg(hourAngle);
	timeDiff = 4 * delta;
	timeUTC = 720 + timeDiff - eqTime;

	return timeUTC;
}

double getElevationAdjustment(double elevation)
{
	double elevationAdjustment = radToDeg(s_acos(earthradius / (earthradius + (elevation / 1000))));
	return elevationAdjustment;
}

double adjustZenith(double zenith, double elevation)
{
	double adjustedZenith = zenith;
	if (zenith == 90.0)
	{
		adjustedZenith = zenith + (solarradius + refraction + getElevationAdjustment(elevation));
	}
	return adjustedZenith;
}

double getUTCSunrise(double JD, location here, double zenith, unsigned int adjustForElevation)
{
	double elevation = adjustForElevation ? here.elevation : 0;
	double adjustedZenith = adjustZenith(zenith, elevation);

	double sunrise = calcSunriseUTC(JD, here.latitude, -here.longitude, adjustedZenith);
	sunrise = sunrise / 60;

	while (sunrise < 0.0)
	{
		sunrise += 24.0;
	}
	while (sunrise >= 24.0)
	{
		sunrise -= 24.0;
	}
	return sunrise;
}

double getUTCSunset(double JD, location here, double zenith, unsigned int adjustForElevation)
{
	double elevation = adjustForElevation ? here.elevation : 0;
	double adjustedZenith = adjustZenith(zenith, elevation);

	double sunset = calcSunsetUTC(JD, here.latitude, -here.longitude, adjustedZenith);
	sunset = sunset / 60;

	while (sunset < 0.0)
	{
		sunset += 24.0;
	}
	while (sunset >= 24.0)
	{
		sunset -= 24.0;
	}
	return sunset;
}
