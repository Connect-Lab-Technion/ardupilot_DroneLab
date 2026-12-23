#include "Copter.h"
#include <AC_Simulink/FCS_model.h>
#include <AC_Simulink/FCS_model_types.h> // Make sure this is included
FCS_model labController;
#include <SRV_Channel/SRV_Channel.h>
#include <AP_Common/AP_Common.h>

#if MODE_SIMULINK_ENABLED

/*
 * ---------------------------------------------------------------------------
 * Mode-99 safety supervisor (Drone Lab, added 2026-12-07, ported to Copter-4.7.3 2026-12-09)
 *
 * Watches ArduPilot's own attitude estimate, gyro, accelerometer and rangefinder,
 * and the model's motor commands. It never changes the commands. When a limit is
 * passed it either disarms and leaves mode 99 (M99_SUP = 2, the cut is latched until
 * mode 99 is entered again) or only announces and logs the event (M99_SUP = 1).
 * The checks run only while the motors run (master switch on and a motor command
 * above zero), so a drone already cut by the master switch is left alone.
 * Log message M99S (10 Hz) holds the 100 ms maxima of every checked signal.
 * ---------------------------------------------------------------------------
 */
const AP_Param::GroupInfo ModeSimulink::var_info[] = {

    // @Param: _SUP
    // @DisplayName: Mode-99 supervisor action
    // @Description: What the mode-99 safety supervisor does when a limit is passed. Cut disarms and leaves mode 99; the cut is latched until mode 99 is entered again. The dashboard watchdog (M99_WD_MS) works in every setting.
    // @Values: 0:Off,1:Warn and log only,2:Cut
    // @User: Standard
    AP_GROUPINFO("_SUP", 1, ModeSimulink, sup_action, 2),

    // @Param: _TILT
    // @DisplayName: Mode-99 lean angle limit
    // @Description: Trip when ArduPilot's lean angle stays above this for 50 ms while the motors run. 0 disables.
    // @Units: deg
    // @Range: 0 90
    // @User: Standard
    AP_GROUPINFO("_TILT", 2, ModeSimulink, sup_tilt_deg, 35),

    // @Param: _RATE
    // @DisplayName: Mode-99 body rate limit
    // @Description: Trip when the gyro rate magnitude stays above this for 50 ms while the motors run. 0 disables.
    // @Units: deg/s
    // @Range: 0 2000
    // @User: Standard
    AP_GROUPINFO("_RATE", 3, ModeSimulink, sup_rate_dps, 300),

    // @Param: _MOT_MAX
    // @DisplayName: Mode-99 motor-at-limit level
    // @Description: Trip when any model motor command (0..1) stays at or above this for M99_MOT_T. The model saturates at 0.95. 0 disables.
    // @Range: 0 1
    // @User: Standard
    AP_GROUPINFO("_MOT_MAX", 4, ModeSimulink, sup_mot_max, 0.94f),

    // @Param: _MOT_AVG
    // @DisplayName: Mode-99 mean motor level
    // @Description: Trip when the mean of the four motor commands stays above this for M99_MOT_T (hover is about 0.40). 0 disables.
    // @Range: 0 1
    // @User: Standard
    AP_GROUPINFO("_MOT_AVG", 5, ModeSimulink, sup_mot_avg, 0.75f),

    // @Param: _MOT_T
    // @DisplayName: Mode-99 motor-limit time
    // @Description: How long M99_MOT_MAX or M99_MOT_AVG must hold before tripping.
    // @Units: s
    // @Range: 0.1 5
    // @User: Standard
    AP_GROUPINFO("_MOT_T", 6, ModeSimulink, sup_mot_time_s, 0.5f),

    // @Param: _ACC
    // @DisplayName: Mode-99 impact limit
    // @Description: Trip when the filtered accelerometer magnitude exceeds this (in g) for 5 ms while the motors run. 0 disables.
    // @Units: gravities
    // @Range: 0 16
    // @User: Standard
    AP_GROUPINFO("_ACC", 7, ModeSimulink, sup_acc_g, 4.0f),

    // @Param: _HGT
    // @DisplayName: Mode-99 height ceiling
    // @Description: Trip when the downward rangefinder reads above this, or out of range high, for 50 ms, or has no data for 500 ms, while the motors run. Also used by the start check. 0 disables all rangefinder checks.
    // @Units: cm
    // @Range: 0 1000
    // @User: Standard
    AP_GROUPINFO("_HGT", 8, ModeSimulink, sup_hgt_cm, 150),

    // @Param: _WD_MS
    // @DisplayName: Mode-99 dashboard watchdog
    // @Description: Leave mode 99 (disarm) when no DASHBOARD_TO_DRONE message arrived for this long. The dashboard sends at 10 Hz. Constrained to 100..2000 ms; works whatever M99_SUP is.
    // @Units: ms
    // @Range: 100 2000
    // @User: Standard
    AP_GROUPINFO("_WD_MS", 9, ModeSimulink, sup_wd_ms, 500),

    // @Param: _TMAX
    // @DisplayName: Mode-99 flight time limit
    // @Description: Trip this long after the motors first ran since entering mode 99. 0 disables.
    // @Units: s
    // @Range: 0 600
    // @User: Standard
    AP_GROUPINFO("_TMAX", 10, ModeSimulink, sup_tmax_s, 0),

    // @Param: _START_TILT
    // @DisplayName: Mode-99 start lean limit
    // @Description: Refuse to enter mode 99 (with M99_SUP = 2) when leaning more than this, or when the rangefinder reads more than 30 cm. 0 disables the lean part.
    // @Units: deg
    // @Range: 0 90
    // @User: Standard
    AP_GROUPINFO("_START_TILT", 11, ModeSimulink, sup_start_tilt_deg, 10),

    // @Param: _MOT_MAP
    // @DisplayName: Mode-99 motor order
    // @Description: How model motors 1..4 are matched to ArduPilot motors 1..4. By place on the frame is right when the native modes (Stabilize) fly with the current FRAME_TYPE and SERVOn_FUNCTION. Straight sends model motor n to ArduPilot motor n, as before this parameter existed (board no. 1). While not chosen, mode 99 is refused if the two differ, because the wrong one flips the drone at take-off.
    // @Values: 0:Not chosen,1:By place on the frame,2:Straight
    // @User: Standard
    AP_GROUPINFO("_MOT_MAP", 12, ModeSimulink, sup_mot_map, 0),

    // @Param: _POS
    // @DisplayName: Mode-99 position hold
    // @Description: Where the roll and pitch references come from. 0 uses the angles sent by the dashboard: nothing stops the drone from drifting. 1 uses the model's own position controller with its optical-flow estimate, and the dashboard's x and y: metres forward and right of the place, and in the heading, where mode 99 was entered. Needs a working optical flow sensor and a model generated with the 2026-12-23 flow values. Read when the mode is entered.
    // @Values: 0:Dashboard angles,1:Position hold
    // @User: Standard
    AP_GROUPINFO("_POS", 13, ModeSimulink, pos_hold, 0),

    AP_GROUPEND
};

ModeSimulink::ModeSimulink(void) : Mode()
{
    AP_Param::setup_object_defaults(this, var_info);
}

// true once cond has held for at least hold_ms; since = start of the current exceedance (0 = none)
static bool sup_held(bool cond, uint32_t now, uint32_t &since, uint32_t hold_ms)
{
    if (!cond) {
        since = 0;
        return false;
    }
    if (since == 0) {
        since = now;
    }
    return now - since >= hold_ms;
}

static float sup_lean_deg(const AP_AHRS &a)
{
    return degrees(acosf(constrain_float(a.cos_roll() * a.cos_pitch(), -1.0f, 1.0f)));
}

void ModeSimulink::supervisor_reset()
{
    sup_tilt_ms = sup_rate_ms = sup_motmax_ms = sup_motavg_ms = sup_acc_ms = 0;
    sup_hgt_ms = sup_rnglost_ms = sup_flowlost_ms = 0;
    sup_run_start_ms = 0;
    sup_log_ms = 0;
    sup_reported = 0;
    sup_running_prev = false;
    sup_pk_valid = false;
    for (uint8_t i = 0; i < 6; i++) {
        sup_pk[i] = 0.0f;
        sup_win[i] = 0.0f;
    }
}

/*
 * Match each model motor to the ArduPilot motor at the same place on the frame.
 * Model order (mixer Controller.Q2Ts): 1 rear left, 2 front left, 3 rear right, 4 front right.
 * Signs below: ArduPilot's roll/pitch/yaw factor of the motor at that place, with the
 * propeller directions the model assumes. false = no match.
 */
bool ModeSimulink::map_motors()
{
    static const int8_t want[4][3] = {
        // roll pitch yaw
        { +1, -1, +1 },     // rear left, CCW
        { +1, +1, -1 },     // front left, CW
        { -1, -1, -1 },     // rear right, CW
        { -1, +1, +1 },     // front right, CCW
    };
    for (uint8_t m = 0; m < 4; m++) {
        bool found = false;
        for (uint8_t i = 0; i < 4; i++) {
            if (!motors->is_motor_enabled(i)) {
                return false;
            }
            if (motors->get_roll_factor(i) * want[m][0] > 0.1f &&
                motors->get_pitch_factor(i) * want[m][1] > 0.1f &&
                motors->get_yaw_factor(i) * want[m][2] > 0.1f) {
                motor_map[m] = i;
                found = true;
            }
        }
        if (!found) {
            return false;
        }
    }
    return true;
}

// start check: level and on the ground (in_flight: level only). false = refuse to enter the mode
bool ModeSimulink::supervisor_start_ok(bool in_flight)
{
    if (sup_action <= 0) {
        return true;
    }
    bool ok = true;
    const float lean = sup_lean_deg(ahrs);
    if (sup_start_tilt_deg > 0 && lean > sup_start_tilt_deg) {
        gcs().send_text(MAV_SEVERITY_CRITICAL, "%s SUP: not level (%.0f deg)", sup_name(), (double)lean);
        ok = false;
    }
    if (sup_hgt_cm > 0 && !in_flight) {
        const RangeFinder::Status rs = copter.rangefinder.status_orient(ROTATION_PITCH_270);
        const float rng = copter.rangefinder.distance_orient(ROTATION_PITCH_270) * 100.0f;
        if (rs == RangeFinder::Status::OutOfRangeHigh || (rs == RangeFinder::Status::Good && rng > 30.0f)) {
            gcs().send_text(MAV_SEVERITY_CRITICAL, "%s SUP: not on ground (%.0f cm)", sup_name(), (double)rng);
            ok = false;
        }
    }
    if (!ok && sup_action >= 2) {
        gcs().send_text(MAV_SEVERITY_CRITICAL, "%s SUP: mode refused", sup_name());
        return false;
    }
    return true;
}

void ModeSimulink::supervisor_report_peaks()
{
    if (!sup_pk_valid) {
        return;
    }
    // t: lean deg, r: rate deg/s, m: max/mean motor, a: accel g, h: rangefinder cm
    gcs().send_text(MAV_SEVERITY_INFO, "%s pk t%.0f r%.0f m%.2f/%.2f a%.1f h%.0f", sup_name(),
                    (double)sup_pk[0], (double)sup_pk[1], (double)sup_pk[2], (double)sup_pk[3],
                    (double)sup_pk[4], (double)sup_pk[5]);
    sup_pk_valid = false;
    for (uint8_t i = 0; i < 6; i++) {
        sup_pk[i] = 0.0f;
    }
}

// called every loop after the model step; true = the mode was left (motors cut)
bool ModeSimulink::supervisor_check(const float mot[4])
{
    if (sup_action <= 0) {
        return false;
    }
    const uint32_t now = AP_HAL::millis();

    float mmax = 0.0f, msum = 0.0f;
    for (uint8_t i = 0; i < 4; i++) {
        mmax = MAX(mmax, mot[i]);
        msum += mot[i];
    }
    const float mavg = msum * 0.25f;
    const bool running = (ref_master_switch != 0) && (mmax > 0.01f);

    const float tilt = sup_lean_deg(ahrs);
    const float rate = degrees(ahrs.get_gyro().length());
    const float acc = ahrs.get_accel().length() / GRAVITY_MSS;
    const RangeFinder::Status rs = copter.rangefinder.status_orient(ROTATION_PITCH_270);
    const float rng = copter.rangefinder.distance_orient(ROTATION_PITCH_270) * 100.0f;
    const float v[6] = {tilt, rate, mmax, mavg, acc, rng};

    uint16_t trig = 0;
    if (running) {
        if (sup_run_start_ms == 0) {
            sup_run_start_ms = now;
        }
        for (uint8_t i = 0; i < 6; i++) {
            sup_pk[i] = MAX(sup_pk[i], v[i]);
        }
        sup_pk_valid = true;

        const uint32_t mot_ms = (uint32_t)(constrain_float(sup_mot_time_s, 0.1f, 5.0f) * 1000.0f);
        if (sup_tilt_deg > 0 && sup_held(tilt > sup_tilt_deg, now, sup_tilt_ms, 50)) {
            trig |= SUP_TILT;
        }
        if (sup_rate_dps > 0 && sup_held(rate > sup_rate_dps, now, sup_rate_ms, 50)) {
            trig |= SUP_RATE;
        }
        if (sup_mot_max > 0 && sup_held(mmax >= sup_mot_max, now, sup_motmax_ms, mot_ms)) {
            trig |= SUP_MOT_MAX;
        }
        if (sup_mot_avg > 0 && sup_held(mavg > sup_mot_avg, now, sup_motavg_ms, mot_ms)) {
            trig |= SUP_MOT_AVG;
        }
        if (sup_acc_g > 0 && sup_held(acc > sup_acc_g, now, sup_acc_ms, 5)) {
            trig |= SUP_ACC;
        }
        if (sup_hgt_cm > 0) {
            const bool high = (rs == RangeFinder::Status::OutOfRangeHigh) ||
                              (rs == RangeFinder::Status::Good && rng > sup_hgt_cm);
            if (sup_held(high, now, sup_hgt_ms, 50)) {
                trig |= SUP_HGT;
            }
            const bool lost = (rs == RangeFinder::Status::NotConnected) || (rs == RangeFinder::Status::NoData);
            if (sup_held(lost, now, sup_rnglost_ms, 500)) {
                trig |= SUP_RNG_LOST;
            }
        }
        // the model would go on with the last flow it saw, and drift away at that speed
        if (pos_active && sup_held(!copter.optflow.healthy(), now, sup_flowlost_ms, 100)) {
            trig |= SUP_FLOW_LOST;
        }
        if (sup_tmax_s > 0 && (now - sup_run_start_ms) >= (uint32_t)sup_tmax_s * 1000U) {
            trig |= SUP_TIME;
        }
    } else {
        sup_tilt_ms = sup_rate_ms = sup_motmax_ms = sup_motavg_ms = sup_acc_ms = 0;
        sup_hgt_ms = sup_rnglost_ms = sup_flowlost_ms = 0;
        if (sup_running_prev) {
            // motors stopped by the dashboard: report this flight's peaks
            supervisor_report_peaks();
        }
    }
    sup_running_prev = running;

    // 10 Hz log of the 100 ms maxima
    for (uint8_t i = 0; i < 6; i++) {
        sup_win[i] = MAX(sup_win[i], v[i]);
    }
#if HAL_LOGGING_ENABLED
    if (now - sup_log_ms >= 100) {
        sup_log_ms = now;
        AP::logger().Write("M99S", "TimeUS,Tilt,Rate,MMax,MAvg,Acc,Rng,Run,Trig", "QffffffBH",
                           AP_HAL::micros64(),
                           (double)sup_win[0], (double)sup_win[1], (double)sup_win[2],
                           (double)sup_win[3], (double)sup_win[4], (double)sup_win[5],
                           (uint8_t)running, (uint16_t)trig);
        for (uint8_t i = 0; i < 6; i++) {
            sup_win[i] = 0.0f;
        }
    }
#endif

    if (trig == 0) {
        return false;
    }
    return supervisor_trip(trig, tilt, rate, mmax, mavg, acc, rng);
}

bool ModeSimulink::supervisor_trip(uint16_t trig, float tilt, float rate, float mmax, float mavg, float acc, float rng)
{
    const bool cut = sup_action >= 2;
    const uint16_t fresh = trig & ~sup_reported;
    if (fresh != 0) {
        sup_reported |= fresh;
        const char *what = !cut ? "WARN" : (supervisor_hands_over(trig) ? "HANDOVER" : "CUT");
        if (fresh & SUP_TILT) {
            gcs().send_text(MAV_SEVERITY_CRITICAL, "%s SUP %s: lean %.0f deg", sup_name(), what, (double)tilt);
        } else if (fresh & SUP_RATE) {
            gcs().send_text(MAV_SEVERITY_CRITICAL, "%s SUP %s: rate %.0f deg/s", sup_name(), what, (double)rate);
        } else if (fresh & SUP_MOT_MAX) {
            gcs().send_text(MAV_SEVERITY_CRITICAL, "%s SUP %s: motor at limit %.2f", sup_name(), what, (double)mmax);
        } else if (fresh & SUP_MOT_AVG) {
            gcs().send_text(MAV_SEVERITY_CRITICAL, "%s SUP %s: mean motor %.2f", sup_name(), what, (double)mavg);
        } else if (fresh & SUP_ACC) {
            gcs().send_text(MAV_SEVERITY_CRITICAL, "%s SUP %s: impact %.1f g", sup_name(), what, (double)acc);
        } else if (fresh & SUP_HGT) {
            gcs().send_text(MAV_SEVERITY_CRITICAL, "%s SUP %s: height %.0f cm", sup_name(), what, (double)rng);
        } else if (fresh & SUP_RNG_LOST) {
            gcs().send_text(MAV_SEVERITY_CRITICAL, "%s SUP %s: rangefinder lost", sup_name(), what);
        } else if (fresh & SUP_FLOW_LOST) {
            gcs().send_text(MAV_SEVERITY_CRITICAL, "%s SUP %s: optical flow lost", sup_name(), what);
        } else if (fresh & SUP_TIME) {
            gcs().send_text(MAV_SEVERITY_CRITICAL, "%s SUP %s: time limit", sup_name(), what);
        }
#if HAL_LOGGING_ENABLED
        AP::logger().Write_Error(LogErrorSubsystem::CRASH_CHECK, LogErrorCode::CRASH_CHECK_LOSS_OF_CONTROL);
#endif
    }
    if (!cut) {
        return false;
    }
    sup_trip_bits = trig;
    supervisor_cut();
    return true;
}

// stop flying the model: mode 99 disarms (in exit()) and goes to Stabilize
void ModeSimulink::supervisor_cut()
{
    exit();
    set_mode(Mode::Number::STABILIZE, ModeReason::CRASH_FAILSAFE);
}

/*
 * Init and run calls for simulink flight mode
 */

// simulink_init - initialise lab controller
bool ModeSimulink::init(bool ignore_checks)
{
    // safety supervisor: start only when level and on the ground
    supervisor_reset();
    if (!supervisor_start_ok()) {
        return false;
    }

    // motor order, see M99_MOT_MAP
    {
        const bool matched = map_motors();
        const bool straight = matched && motor_map[0] == 0 && motor_map[1] == 1 && motor_map[2] == 2 && motor_map[3] == 3;
        if (sup_mot_map == 2) {
            for (uint8_t m = 0; m < 4; m++) {
                motor_map[m] = m;
            }
        } else if (!matched || (sup_mot_map != 1 && !straight)) {
            gcs().send_text(MAV_SEVERITY_CRITICAL, matched ? "M99: choose the motor order, M99_MOT_MAP"
                                                           : "M99: motor layout does not match the model");
            return false;
        }
    }

    // where roll and pitch references come from, see M99_POS
    pos_active = pos_hold > 0;
    if (pos_active && !copter.optflow.healthy()) {
        pos_active = false;
        gcs().send_text(MAV_SEVERITY_CRITICAL, "M99: refused, no optical flow for M99_POS 1");
        return false;
    }
    // The generated code is not in git, so check that it has the 2026-12-23 flow values. With the older ones
    // (height plus 2, then divided by 100) the model sees almost no velocity, and holding the position is a fly-away
    if (pos_active && !is_zero((float)FCS_model::FCS_model_P.Bias2_Bias)) {
        pos_active = false;
        gcs().send_text(MAV_SEVERITY_CRITICAL, "M99: refused, model has the old flow values");
        return false;
    }
    FCS_model::FCS_model_P.Pos1Dashboard0_Value = pos_active ? 1.0 : 0.0;

    // initialise the lab controller, with the reference filters as generated (mode 98 may have changed them). The
    // position loop needs faster ones: with 3 rad/s its angle command arrives too late and the drone circles
    if (!ModeSimulinkRC::set_stick_filter(pos_active ? POS_FILTER_W : ModeSimulinkRC::MODEL_FILTER_W) && pos_active) {
        pos_active = false;
        gcs().send_text(MAV_SEVERITY_CRITICAL, "M99: refused, reference filter unknown for M99_POS 1");
        return false;
    }
    labController.initialize();

    // arm motors
    arm_motors();

    // Start timers
    start_time = AP_HAL::millis();
    last_dashboard_msg_ms = AP_HAL::millis();
    last_drone_msg_ms = AP_HAL::millis();

    // // set the home for the ahrs TODO: returns zeros
    // copter.set_home_to_current_location_inflight();

    // turn on notify leds
    AP_Notify::flags.esc_calibration = true;

    // set the initial motor out values
    motor_out_1 = 0.0f;
    motor_out_2 = 0.0f;
    motor_out_3 = 0.0f;
    motor_out_4 = 0.0f;

    // set the initial reference values
    ref_time_world = 0.0f;
    ref_master_switch = 0;
    ref_power_gain = 0.0f;
    ref_pos_x = 0.0f;
    ref_pos_y = 0.0f;
    ref_pos_z = 0.0f;
    ref_orient_yaw = 0.0f;
    ref_orient_pitch = 0.0f;
    ref_orient_roll = 0.0f;

    // Initialize stored structures
    memset(&mavlink_data, 0, sizeof(mavlink_data));

    gcs().send_text(MAV_SEVERITY_INFO, "SIMULINK: intitialised");
    // which generated gains are in this build: the firmware version alone does not tell (1000 x kp of roll and pitch; board no. 1: 0.75 1.00)
    gcs().send_text(MAV_SEVERITY_INFO, "M99: %s, 1000 kp %.2f %.2f", pos_active ? "position hold" : "dashboard angles",
                    (double)(FCS_model::FCS_model_P.kp_rol * 1000.0), (double)(FCS_model::FCS_model_P.kp_pit * 1000.0));
    return true;
}

bool ModeSimulink::check_if_received_message_from_dashboard(uint32_t threshold_ms)
{
    const uint32_t dashboard_msg_time = AP_HAL::millis() - last_dashboard_msg_ms;
    if (dashboard_msg_time <= threshold_ms)
    {
        return false;
    }
    // Send a warning message to the GCS
    gcs().send_text(MAV_SEVERITY_CRITICAL, "M99 SUP CUT: no dashboard msg %u ms", (unsigned)dashboard_msg_time);
    // Run internal exit function
    exit();
    // Switch back to the default mode
    set_mode(Mode::Number::STABILIZE, ModeReason::GCS_FAILSAFE);
    return true;
}

// read ArduPilot's sensors into the model's in_parameters bus (modes 98 and 99)
void ModeSimulink::read_parameters(in_parameters &parameter_data)
{
    ////////////////////////////////////////////////////////
    // Prepare the arguments for the controller, given by the generated ert_main ------------

    Vector3f accel_vals = ahrs.get_accel() - ahrs.get_accel_bias();

    Vector3f gyro_vals = ahrs.get_gyro();

    Vector2f optFlow_Rate = copter.optflow.flowRate();

    float current = 0.0f;

    // ESC telemetry data, rpm
    float gather_rpm[4];
    for (int i = 0; i < 4; i++)
    {
        float rpm;
        if (copter.esc_telem.get_rpm(i, rpm))
        {
            // gcs().send_text(MAV_SEVERITY_INFO, "SIMULINK: ESC %i RPM: %f", i, rpm);
            gather_rpm[i] = rpm;
        }
        else
        {
            gather_rpm[i] = 0.0f;
        }
    }
    float arg_rpm[4]{gather_rpm[0], gather_rpm[1], gather_rpm[2], gather_rpm[3]};

    // Vector3f position;
    // float arg_pos_est[3];
    // if (ahrs.get_relative_position_NED_origin(position)) {
    //     arg_pos_est[0] = position.x;
    //     arg_pos_est[1] = position.y;
    //     arg_pos_est[2] = position.z;
    // } else {
    //     // This should instead return the previous value
    //     // Assign the previous values to arg_pos_est
    //     arg_pos_est[0] = 0.0F;
    //     arg_pos_est[1] = 0.0F;
    //     arg_pos_est[2] = 0.0F;
    // }

    // Vector3f velocity;
    // float arg_vel_est[3];
    // if (ahrs.get_velocity_NED(velocity)) {
    //     arg_vel_est[0] = velocity.x;
    //     arg_vel_est[1] = velocity.y;
    //     arg_vel_est[2] = velocity.z;
    // } else {
    //     // This should instead return the previous value
    //     // Assign the previous values to arg_vel_est
    //     arg_vel_est[0] = 0.0F;
    //     arg_vel_est[1] = 0.0F;
    //     arg_vel_est[2] = 0.0F;
    // }

    parameter_data.accelerometer_x = (real_T)accel_vals.x;
    parameter_data.accelerometer_y = (real_T)accel_vals.y;
    parameter_data.accelerometer_z = (real_T)accel_vals.z;
    parameter_data.gyroscope_x = (real_T)gyro_vals.x;
    parameter_data.gyroscope_y = (real_T)gyro_vals.y;
    parameter_data.gyroscope_z = (real_T)gyro_vals.z;
    parameter_data.opticalflow_x = (real_T)optFlow_Rate.x;
    parameter_data.opticalflow_y = (real_T)optFlow_Rate.y;
    parameter_data.barometer_pressure = (real_T)copter.barometer.get_pressure();
    // rangefinder input stays in whole centimetres, as on 4.4 (4.7 only has the cm accessor with scripting)
    parameter_data.rangefinder_distance = (real_T)(uint16_t)(copter.rangefinder.distance_orient(ROTATION_PITCH_270) * 100.0f);
    parameter_data.rpm_1 = (real_T)arg_rpm[0];
    parameter_data.rpm_2 = (real_T)arg_rpm[1];
    parameter_data.rpm_3 = (real_T)arg_rpm[2];
    parameter_data.rpm_4 = (real_T)arg_rpm[3];
    parameter_data.battery_voltage = (real_T)copter.battery.voltage();
    parameter_data.battery_current = (real_T)(copter.battery.current_amps(current) ? current : 0.0F);
    parameter_data.yaw = (real_T)ahrs.get_yaw_rad();
}

// model motor commands (0..1, model order) to PWM (modes 98 and 99)
void ModeSimulink::set_motor_outputs(const out_controllers &controller_outputs)
{
    // PWM output is between 1000 and 2000 (0% - 100%)
    motor_out_1 = (float)controller_outputs.motor1 * 1000 + 1000;
    motor_out_2 = (float)controller_outputs.motor2 * 1000 + 1000;
    motor_out_3 = (float)controller_outputs.motor3 * 1000 + 1000;
    motor_out_4 = (float)controller_outputs.motor4 * 1000 + 1000;
}

// fill the DRONE_TO_DASHBOARD message (modes 98 and 99)
void ModeSimulink::store_telemetry(const in_dashboard &dashboard_data, const in_parameters &parameter_data,
                                   const out_controllers &controller_outputs, const out_estimators &estimator_outputs,
                                   const out_sensors &sensor_outputs)
{
    /////////////////////////////////////////////////////////
    // Create mavlink structure and populate from stored Simulink structures
    // Lock mutex before accessing shared data
    {
        WITH_SEMAPHORE(mavlink_data_mutex);

        // Dashboard inputs
        mavlink_data.in_dashboard_time_world = (float)dashboard_data.time_world;
        mavlink_data.in_dashboard_master_switch = (float)dashboard_data.master_switch;
        mavlink_data.in_dashboard_power = (float)dashboard_data.power;
        mavlink_data.in_dashboard_ref_x = (float)dashboard_data.ref_x;
        mavlink_data.in_dashboard_ref_y = (float)dashboard_data.ref_y;
        mavlink_data.in_dashboard_ref_z = (float)dashboard_data.ref_z;
        mavlink_data.in_dashboard_ref_yaw = (float)dashboard_data.ref_yaw;
        mavlink_data.in_dashboard_ref_pitch = (float)dashboard_data.ref_pitch;
        mavlink_data.in_dashboard_ref_roll = (float)dashboard_data.ref_roll;

        // Parameter inputs
        mavlink_data.in_parameters_accelerometer_x = (float)parameter_data.accelerometer_x;
        mavlink_data.in_parameters_accelerometer_y = (float)parameter_data.accelerometer_y;
        mavlink_data.in_parameters_accelerometer_z = (float)parameter_data.accelerometer_z;
        mavlink_data.in_parameters_gyroscope_x = (float)parameter_data.gyroscope_x;
        mavlink_data.in_parameters_gyroscope_y = (float)parameter_data.gyroscope_y;
        mavlink_data.in_parameters_gyroscope_z = (float)parameter_data.gyroscope_z;
        mavlink_data.in_parameters_battery_voltage = (float)parameter_data.battery_voltage;
        mavlink_data.in_parameters_battery_current = (float)parameter_data.battery_current;
        mavlink_data.in_parameters_opticalflow_x = (float)parameter_data.opticalflow_x;
        mavlink_data.in_parameters_opticalflow_y = (float)parameter_data.opticalflow_y;
        mavlink_data.in_parameters_barometer_pressure = (float)parameter_data.barometer_pressure;
        mavlink_data.in_parameters_rangefinder_distance = (float)parameter_data.rangefinder_distance;
        mavlink_data.in_parameters_rpm_1 = (float)parameter_data.rpm_1;
        mavlink_data.in_parameters_rpm_2 = (float)parameter_data.rpm_2;
        mavlink_data.in_parameters_rpm_3 = (float)parameter_data.rpm_3;
        mavlink_data.in_parameters_rpm_4 = (float)parameter_data.rpm_4;
        mavlink_data.in_parameters_yaw = (float)parameter_data.yaw;

        // Estimator outputs
        mavlink_data.out_estimators_orient_roll = (float)estimator_outputs.orient_roll;
        mavlink_data.out_estimators_orient_pitch = (float)estimator_outputs.orient_pitch;
        mavlink_data.out_estimators_orient_yaw = (float)estimator_outputs.orient_yaw;
        mavlink_data.out_estimators_orient_rate_roll = (float)estimator_outputs.orient_rate_roll;
        mavlink_data.out_estimators_orient_rate_pitch = (float)estimator_outputs.orient_rate_pitch;
        mavlink_data.out_estimators_orient_rate_yaw = (float)estimator_outputs.orient_rate_yaw;
        mavlink_data.out_estimators_pos_x = (float)estimator_outputs.pos_x;
        mavlink_data.out_estimators_pos_y = (float)estimator_outputs.pos_y;
        mavlink_data.out_estimators_pos_z = (float)estimator_outputs.pos_z;
        mavlink_data.out_estimators_pos_dx = (float)estimator_outputs.pos_dx;
        mavlink_data.out_estimators_pos_dy = (float)estimator_outputs.pos_dy;
        mavlink_data.out_estimators_pos_dz = (float)estimator_outputs.pos_dz;
        mavlink_data.out_estimators_battery_SOC = (float)estimator_outputs.battery_SOC;

        // Controller outputs
        mavlink_data.out_controllers_motor1 = (float)controller_outputs.motor1;
        mavlink_data.out_controllers_motor2 = (float)controller_outputs.motor2;
        mavlink_data.out_controllers_motor3 = (float)controller_outputs.motor3;
        mavlink_data.out_controllers_motor4 = (float)controller_outputs.motor4;
        mavlink_data.out_controllers_cmd_thrust = (float)controller_outputs.cmd_thrust;
        mavlink_data.out_controllers_cmd_tau_roll = (float)controller_outputs.cmd_tau_roll;
        mavlink_data.out_controllers_cmd_tau_pitch = (float)controller_outputs.cmd_tau_pitch;
        mavlink_data.out_controllers_cmd_tau_yaw = (float)controller_outputs.cmd_tau_yaw;
        mavlink_data.out_controllers_cmd_roll = (float)controller_outputs.cmd_roll;
        mavlink_data.out_controllers_cmd_pitch = (float)controller_outputs.cmd_pitch;
        mavlink_data.out_controllers_cmd_yaw = (float)controller_outputs.cmd_yaw;

        // Sensor outputs
        mavlink_data.out_sensors_clock = (float)sensor_outputs.clock;
        mavlink_data.out_sensors_accelerometer_x = (float)sensor_outputs.accelerometer_x;
        mavlink_data.out_sensors_accelerometer_y = (float)sensor_outputs.accelerometer_y;
        mavlink_data.out_sensors_accelerometer_z = (float)sensor_outputs.accelerometer_z;
        mavlink_data.out_sensors_gyroscope_x = (float)sensor_outputs.gyroscope_x;
        mavlink_data.out_sensors_gyroscope_y = (float)sensor_outputs.gyroscope_y;
        mavlink_data.out_sensors_gyroscope_z = (float)sensor_outputs.gyroscope_z;
        mavlink_data.out_sensors_barometer_pressure = (float)sensor_outputs.barometer_pressure;
        mavlink_data.out_sensors_rangefinder_distance = (float)sensor_outputs.rangefinder_distance;
    }
}

// simulink_run - runs the simulink controller
// is called at 400Hz for most flight controllers. Always greater than 100Hz
void ModeSimulink::run()
{
    // disarmed by the arm switch, a ground station or a failsafe: leave the mode, so that arming
    // again cannot restart the model. Mode 99 has to be selected again
    if (!motors->armed()) {
        gcs().send_text(MAV_SEVERITY_CRITICAL, "M99: disarmed, leaving mode 99");
        exit();
        set_mode(Mode::Number::STABILIZE, ModeReason::UNKNOWN);
        return;
    }

    // check if we have received a message from the dashboard within a given time, otherwise exit
    // dashboard watchdog, M99_WD_MS (was a fixed 2000 ms)
    if (check_if_received_message_from_dashboard((uint32_t)constrain_int16(sup_wd_ms, 100, 2000))) {
        return;
    }

    ////////////////////////////////////////////////////////
    // Prepare input structures for the new step function interface
    in_dashboard dashboard_data = {};
    dashboard_data.time_world = (real_T)ref_time_world;
    dashboard_data.master_switch = (boolean_T)ref_master_switch;
    dashboard_data.power = (real_T)ref_power_gain;
    dashboard_data.ref_x = (real_T)ref_pos_x;
    dashboard_data.ref_y = (real_T)ref_pos_y;
    dashboard_data.ref_z = (real_T)ref_pos_z;
    dashboard_data.ref_yaw = (real_T)ref_orient_yaw;
    dashboard_data.ref_pitch = (real_T)ref_orient_pitch;
    dashboard_data.ref_roll = (real_T)ref_orient_roll;

    in_parameters parameter_data = {};
    read_parameters(parameter_data);

    // Output structures
    out_controllers controller_outputs = {};
    out_estimators estimator_outputs = {};
    out_sensors sensor_outputs = {};

    // Step the model with new structure interface
    labController.step(&dashboard_data, &parameter_data,
                       &controller_outputs, &estimator_outputs, &sensor_outputs);

    // safety supervisor: watches only, never changes the commands; may disarm and leave the mode
    {
        const float sup_mot[4] = {(float)controller_outputs.motor1, (float)controller_outputs.motor2,
                                  (float)controller_outputs.motor3, (float)controller_outputs.motor4};
        if (supervisor_check(sup_mot)) {
            return;
        }
    }

    set_motor_outputs(controller_outputs);
    store_telemetry(dashboard_data, parameter_data, controller_outputs, estimator_outputs, sensor_outputs);
}

// send_modeSimulink_log
void ModeSimulink::send_drone_to_dashboard(uint8_t chan)
{
    // Rate limit: 20 ms = 50 Hz, 10 ms = 100 Hz, 40 ms = 25 Hz
    const uint32_t interval_ms = 10; // 50 Hz is usually ideal for Wi-Fi
    const uint32_t now = AP_HAL::millis();
    if (now - last_drone_msg_ms < interval_ms)
    {
        return;
    }
    last_drone_msg_ms = now;

    // Create a local copy to avoid holding the mutex during the mavlink send
    mavlink_drone_to_dashboard_t local_mavlink_data;
    {
        WITH_SEMAPHORE(mavlink_data_mutex);
        local_mavlink_data = mavlink_data;
    }

    // Send the mavlink message using the local copy
    mavlink_msg_drone_to_dashboard_send_struct((mavlink_channel_t)chan, &local_mavlink_data);
}

void ModeSimulink::exit()
{
    supervisor_report_peaks();

    disarm_motors();

    // turn off notify leds
    AP_Notify::flags.esc_calibration = false;
}

void ModeSimulink::disarm_motors()
{
    // re-enable failsafes, also when something else has disarmed already
    g.failsafe_throttle.load();
    g.failsafe_gcs.load();
    g.fs_ekf_action.load();
    hal.rcout->enable_channel_mask_updates();
    copter.arming.set_armed_by_mode(false);

    if (!hal.util->get_soft_armed())
    {
        return;
    }

    // disarm
    motors->armed(false);
    hal.util->set_soft_armed(false);

    // un-reverse the motors
    change_motor_direction(false);
}

void ModeSimulink::change_motor_direction(bool reverse)
{
    AP_HAL::RCOutput::BLHeliDshotCommand direction = reverse ? AP_HAL::RCOutput::DSHOT_REVERSE : AP_HAL::RCOutput::DSHOT_NORMAL;
    AP_HAL::RCOutput::BLHeliDshotCommand inverse_direction = reverse ? AP_HAL::RCOutput::DSHOT_NORMAL : AP_HAL::RCOutput::DSHOT_REVERSE;

    if (!hal.rcout->get_reversed_mask())
    {
        hal.rcout->send_dshot_command(direction, AP_HAL::RCOutput::ALL_CHANNELS, 0, 10, true);
    }
    else
    {
        for (uint8_t i = 0; i < AP_MOTORS_MAX_NUM_MOTORS; ++i)
        {
            if (!motors->is_motor_enabled(i))
            {
                continue;
            }

            if ((hal.rcout->get_reversed_mask() & (1U << i)) == 0)
            {
                hal.rcout->send_dshot_command(direction, i, 0, 10, true);
            }
            else
            {
                hal.rcout->send_dshot_command(inverse_direction, i, 0, 10, true);
            }
        }
    }
}

void ModeSimulink::arm_motors() // TODO: add failsafes
{
    if (hal.util->get_soft_armed())
    {
        return;
    }

    // stop the spoolup block activating
    motors->set_spoolup_block(false);

    // reverse the motors
    hal.rcout->disable_channel_mask_updates();
    change_motor_direction(false);

    // disable throttle and gps failsafe
    g.failsafe_throttle.set(FS_THR_DISABLED);
    g.failsafe_gcs.set(FS_GCS_DISABLED);
    g.fs_ekf_action.set(0);

    // arm
    motors->armed(true);
    hal.util->set_soft_armed(true);
    copter.arming.set_armed_by_mode(true);
}

// actually write values to the motors
void ModeSimulink::output_to_motors()
{

    // check if motor are allowed to spin
    const bool allow_output = motors->armed() && motors->get_interlock();
    if (allow_output)
    {

        float motor_outputs[] = {motor_out_1, motor_out_2, motor_out_3, motor_out_4};

        // convert output to PWM and send to each motor
        int8_t i;
        for (i = 0; i <= 3; i++)
        {
            if (motors->is_motor_enabled(motor_map[i]))
            {
                motors->rc_write(motor_map[i], motor_outputs[i]);
            }
        }
    } else {
        // never leave the last command standing
        for (uint8_t i = 0; i < 4; i++) {
            if (motors->is_motor_enabled(motor_map[i])) {
                motors->rc_write(motor_map[i], motors->get_pwm_output_min());
            }
        }
    }
}

// handle a mavlink message coming in from the dashboard
void ModeSimulink::handle_message(const mavlink_message_t &msg)
{
    // keep track of the last time we received a message from the dashboard
    last_dashboard_msg_ms = AP_HAL::millis();

    if (msg.msgid != MAVLINK_MSG_ID_DASHBOARD_TO_DRONE)
    {
        return;
    }
    mavlink_dashboard_to_drone_t m;
    mavlink_msg_dashboard_to_drone_decode(&msg, &m);
    ref_time_world = (float)m.time_world; // Convert double to float
    ref_master_switch = m.master_switch;
    ref_power_gain = (float)m.power;       // Convert double to float
    ref_pos_x = (float)m.ref_x;            // Convert double to float
    ref_pos_y = (float)m.ref_y;            // Convert double to float
    ref_pos_z = (float)m.ref_z;            // Convert double to float
    ref_orient_yaw = (float)m.ref_yaw;     // Convert double to float
    ref_orient_pitch = (float)m.ref_pitch; // Convert double to float
    ref_orient_roll = (float)m.ref_roll;   // Convert double to float
}

#endif