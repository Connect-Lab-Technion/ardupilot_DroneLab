#include "Copter.h"

#if MODE_SIMULINK_ENABLED

#include <AC_Simulink/FCS_model.h>
#include <AC_Simulink/FCS_model_types.h>

extern FCS_model labController;     // the one model instance, defined in mode_simulink.cpp

/*
 * ---------------------------------------------------------------------------
 * Mode 98: the Simulink model flown from the RC transmitter (Drone Lab, 2026-12-22)
 *
 * The same generated FCS_model as mode 99 estimates the attitude and computes the roll,
 * pitch and yaw torques. What differs from mode 99:
 *   - roll/pitch stick = angle reference, yaw stick = yaw rate (integrated into ref_yaw)
 *   - throttle stick = collective motor command, with the same curve as Stabilize. The
 *     model's altitude loop runs but its thrust is not used, so no rangefinder is needed
 *   - normal ArduPilot arming, arming checks and failsafes. Entering the mode does not arm,
 *     and leaving it does not disarm: the pilot can switch to Stabilize or Loiter in flight,
 *     and back to mode 98 when M98_AIR is set
 *   - the stick filter is faster than the generated one (M98_STICK), to feel like Stabilize
 *   - no dashboard is needed. Telemetry (msg 9902) has the same layout as in mode 99
 *   - model motors are matched to ArduPilot motors by position, so the SERVOn_FUNCTION
 *     order that the native modes need works here too
 *
 * ArduPilot's own motor library keeps running underneath: it does the spool-up, idle,
 * interlock and disarmed output. The model's commands replace its output only while the
 * spool state is THROTTLE_UNLIMITED.
 * ---------------------------------------------------------------------------
 */

const AP_Param::GroupInfo ModeSimulinkRC::var_info[] = {

    // Supervisor parameters: same meaning as M99_*, separate values.

    // @Param: _SUP
    // @DisplayName: Mode-98 supervisor action
    // @Description: What the safety supervisor does in mode 98 when a limit is passed. Cut disarms and goes to Stabilize. Split goes to Stabilize with the motors running when the model has lost control (lean, body rate, output not a number) and cuts on every other limit (impact, motors at their limit).
    // @Values: 0:Off,1:Warn and log only,2:Cut,3:Split
    // @User: Standard
    AP_GROUPINFO("_SUP", 1, ModeSimulinkRC, sup_action, 2),

    // @Param: _TILT
    // @DisplayName: Mode-98 lean angle limit
    // @Description: See M99_TILT
    // @Units: deg
    // @Range: 0 90
    // @User: Standard
    AP_GROUPINFO("_TILT", 2, ModeSimulinkRC, sup_tilt_deg, 35),

    // @Param: _RATE
    // @DisplayName: Mode-98 body rate limit
    // @Description: See M99_RATE
    // @Units: deg/s
    // @Range: 0 2000
    // @User: Standard
    AP_GROUPINFO("_RATE", 3, ModeSimulinkRC, sup_rate_dps, 300),

    // @Param: _MOT_MAX
    // @DisplayName: Mode-98 motor-at-limit level
    // @Description: See M99_MOT_MAX
    // @Range: 0 1
    // @User: Standard
    AP_GROUPINFO("_MOT_MAX", 4, ModeSimulinkRC, sup_mot_max, 0.94f),

    // @Param: _MOT_AVG
    // @DisplayName: Mode-98 mean motor level
    // @Description: See M99_MOT_AVG
    // @Range: 0 1
    // @User: Standard
    AP_GROUPINFO("_MOT_AVG", 5, ModeSimulinkRC, sup_mot_avg, 0.75f),

    // @Param: _MOT_T
    // @DisplayName: Mode-98 motor-limit time
    // @Description: See M99_MOT_T
    // @Units: s
    // @Range: 0.1 5
    // @User: Standard
    AP_GROUPINFO("_MOT_T", 6, ModeSimulinkRC, sup_mot_time_s, 0.5f),

    // @Param: _ACC
    // @DisplayName: Mode-98 impact limit
    // @Description: See M99_ACC
    // @Units: gravities
    // @Range: 0 16
    // @User: Standard
    AP_GROUPINFO("_ACC", 7, ModeSimulinkRC, sup_acc_g, 4.0f),

    // @Param: _HGT
    // @DisplayName: Mode-98 height ceiling
    // @Description: See M99_HGT. Off by default, because the pilot controls the height and mode 98 does not need the rangefinder.
    // @Units: cm
    // @Range: 0 1000
    // @User: Standard
    AP_GROUPINFO("_HGT", 8, ModeSimulinkRC, sup_hgt_cm, 0),

    // index 9 (_WD_MS, the dashboard watchdog) does not apply to mode 98

    // @Param: _TMAX
    // @DisplayName: Mode-98 flight time limit
    // @Description: See M99_TMAX
    // @Units: s
    // @Range: 0 600
    // @User: Standard
    AP_GROUPINFO("_TMAX", 10, ModeSimulinkRC, sup_tmax_s, 0),

    // @Param: _START_TILT
    // @DisplayName: Mode-98 start lean limit
    // @Description: See M99_START_TILT
    // @Units: deg
    // @Range: 0 90
    // @User: Standard
    AP_GROUPINFO("_START_TILT", 11, ModeSimulinkRC, sup_start_tilt_deg, 10),

    // @Param: _ANGLE
    // @DisplayName: Mode-98 maximum lean angle
    // @Description: Roll and pitch reference at full stick. Keep it well below M98_TILT.
    // @Units: deg
    // @Range: 5 30
    // @User: Standard
    AP_GROUPINFO("_ANGLE", 20, ModeSimulinkRC, rc_angle_max_deg, 15),

    // @Param: _YAW_RATE
    // @DisplayName: Mode-98 maximum yaw rate
    // @Description: Rate of the yaw reference at full stick. The model's yaw torque limit is small, so high values only make the reference run ahead of the drone.
    // @Units: deg/s
    // @Range: 5 180
    // @User: Standard
    AP_GROUPINFO("_YAW_RATE", 21, ModeSimulinkRC, rc_yaw_rate_dps, 45),

    // @Param: _AIR
    // @DisplayName: Mode-98 entry in flight
    // @Description: 1 allows switching to mode 98 in flight. The model then runs in the background in every mode except 99, so that its attitude estimate is ready. This costs processor time: check the PM log message on the bench first.
    // @Values: 0:On the ground only,1:Also in flight
    // @User: Standard
    AP_GROUPINFO("_AIR", 22, ModeSimulinkRC, rc_air_entry, 0),

    // @Param: _STICK
    // @DisplayName: Mode-98 stick response
    // @Description: Speed of the filter between the sticks and the model's attitude controller. 3 is the filter as generated from Simulink. Takes effect when the model is started (entry on the ground, or boot with M98_AIR 1).
    // @Units: rad/s
    // @Range: 3 30
    // @User: Standard
    AP_GROUPINFO("_STICK", 23, ModeSimulinkRC, rc_stick_w, 20),

    AP_GROUPEND
};

// how far the yaw reference may run ahead of the model's yaw estimate
static const float RC_YAW_LEASH_RAD = radians(45.0f);
// take-off is held until the model's roll and pitch agree with ArduPilot's within this
static const float RC_SETTLE_RAD = radians(5.0f);
// constant height reference. Its only effect is to enable the model's attitude loop, which needs ref_z < 0
static const float RC_REF_Z_M = -0.5f;

ModeSimulinkRC::ModeSimulinkRC(void) : ModeSimulink()
{
    AP_Param::setup_object_defaults(this, var_info);
}

/*
 * The model smooths every reference with a second-order filter (3 rad/s, damping 0.707), which
 * makes the sticks feel slow. The filter coefficients are plain variables in the generated code,
 * so mode 98 runs the roll, pitch and yaw reference filters at M98_STICK instead. Estimator and
 * controller are not touched, and mode 99 puts the generated values back.
 * false = the generated filter is not the one expected here; nothing is changed then.
 * To do: make the filter speed an input of the Simulink model, and remove this.
 */
static void stick_filter_coeffs(double w, double A[2], double C[2], double B)
{
    // zero-order-hold discretisation of w^2 / (s^2 + 2 z w s + w^2) at 400 Hz, z = 1/sqrt(2).
    // With this damping the decay rate and the oscillation frequency are equal, so one small number
    // x (at most 0.053) gives everything. Power series, because the double-precision maths functions
    // are not allowed on the flight controller and single precision is too coarse for C
    const double x = M_SQRT1_2 * w * 0.0025;
    const double x2 = x * x;
    const double e = 1 - x + x2 / 2 - x2 * x / 6 + x2 * x2 / 24 - x2 * x2 * x / 120 + x2 * x2 * x2 / 720;   // exp(-x)
    const double c = 1 - x2 / 2 + x2 * x2 / 24 - x2 * x2 * x2 / 720;                                       // cos(x)
    const double q = x - x2 * x / 6 + x2 * x2 * x / 120;                                                    // sin(x)
    A[0] = 2 * e * c;
    A[1] = -e * e;
    C[0] = (1 - e * (c + q)) / B;
    C[1] = (e * e + e * (q - c)) / B;
}

bool ModeSimulinkRC::set_stick_filter(float w)
{
    auto &P = FCS_model::FCS_model_P;
    struct { real_T *A, *C; real_T B; } f[3] = {
        { P.DiscreteStateSpace_A_n, P.DiscreteStateSpace_C_a,  P.DiscreteStateSpace_B_p },    // roll
        { P.DiscreteStateSpace_A_j, P.DiscreteStateSpace_C_al, P.DiscreteStateSpace_B_d },    // pitch
        { P.DiscreteStateSpace_A_f, P.DiscreteStateSpace_C_c,  P.DiscreteStateSpace_B_l },    // yaw
    };
    static bool checked, known;
    static real_T gen[3][4];        // the generated values
    if (!checked) {
        checked = known = true;
        for (uint8_t i = 0; i < 3; i++) {
            double A[2], C[2];
            stick_filter_coeffs(MODEL_FILTER_W, A, C, f[i].B);
            // the firmware is compiled with single-precision constants, so allow for their rounding
            known = known && fabsf((float)(A[0] - f[i].A[0])) < 1e-6f && fabsf((float)(A[1] - f[i].A[1])) < 1e-6f &&
                    fabsf((float)(C[0] - f[i].C[0])) < 1e-6f && fabsf((float)(C[1] - f[i].C[1])) < 1e-6f;
            gen[i][0] = f[i].A[0]; gen[i][1] = f[i].A[1]; gen[i][2] = f[i].C[0]; gen[i][3] = f[i].C[1];
        }
    }
    if (!known) {
        return false;
    }
    for (uint8_t i = 0; i < 3; i++) {
        if (w <= MODEL_FILTER_W) {
            f[i].A[0] = gen[i][0]; f[i].A[1] = gen[i][1]; f[i].C[0] = gen[i][2]; f[i].C[1] = gen[i][3];
        } else {
            stick_filter_coeffs(w, f[i].A, f[i].C, f[i].B);
        }
    }
    return true;
}

// put the model in its start state, with mode 98's stick filter
void ModeSimulinkRC::start_model()
{
    if (!set_stick_filter(constrain_float(rc_stick_w, MODEL_FILTER_W, 30.0f))) {
        gcs().send_text(MAV_SEVERITY_WARNING, "M98: stick filter unknown, slow sticks");
    }
    FCS_model::FCS_model_P.Pos1Dashboard0_Value = 0.0;      // mode 99 may have switched its position controller on
    labController.initialize();
    est_roll = est_pitch = est_yaw = 0.0f;
    yaw_ref = 0.0f;
    bg_settled_ms = 0;
    start_time = AP_HAL::millis();
}

bool ModeSimulinkRC::init(bool ignore_checks)
{
    // The model's attitude estimate starts at zero and settles over several seconds. In flight the
    // mode can only be entered when the model already runs in the background and has settled
    const bool in_flight = motors->armed() && (!copter.ap.land_complete || !copter.ap.throttle_zero);
    if (in_flight) {
        if (rc_air_entry <= 0) {
            gcs().send_text(MAV_SEVERITY_CRITICAL, "M98: enter on the ground, throttle down");
            return false;
        }
        if (!bg_running || bg_settled_ms == 0 || AP_HAL::millis() - bg_settled_ms < 1000) {
            gcs().send_text(MAV_SEVERITY_CRITICAL, "M98: refused, estimate not settled (r%.0f p%.0f deg)",
                            (double)degrees(est_roll - ahrs.get_roll_rad()), (double)degrees(est_pitch - ahrs.get_pitch_rad()));
            return false;
        }
    }
    supervisor_reset();
    if (!supervisor_start_ok(in_flight)) {
        return false;
    }
    if (!map_motors()) {
        gcs().send_text(MAV_SEVERITY_CRITICAL, "M98: motor layout does not match the model");
        return false;
    }

    if (in_flight) {
        yaw_ref = est_yaw;      // hold the heading of this moment; the filters already follow sticks and heading
    } else {
        start_model();
    }

    motor_out_1 = motor_out_2 = motor_out_3 = motor_out_4 = 0.0f;
    model_active = false;
    settle_msg_ms = 0;
    ref_master_switch = 0;
    last_drone_msg_ms = AP_HAL::millis();
    {
        WITH_SEMAPHORE(mavlink_data_mutex);
        memset(&mavlink_data, 0, sizeof(mavlink_data));
    }

    gcs().send_text(MAV_SEVERITY_INFO, "M98: motors %u%u%u%u", (unsigned)motor_map[0] + 1, (unsigned)motor_map[1] + 1,
                    (unsigned)motor_map[2] + 1, (unsigned)motor_map[3] + 1);
    // which generated gains are in this build: the firmware version alone does not tell (board no. 1: 0.75 and 1.00)
    gcs().send_text(MAV_SEVERITY_INFO, "M98: model gains kp roll %.2f pitch %.2f e-3",
                    (double)(FCS_model::FCS_model_P.kp_rol * 1000.0), (double)(FCS_model::FCS_model_P.kp_pit * 1000.0));
    return true;
}

void ModeSimulinkRC::run()
{
    // ---- take-off gate and spool state ----
    const bool throttle_zero = copter.ap.throttle_zero;
    bool spin_up = !throttle_zero || !copter.ap.land_complete;   // in the air, zero throttle keeps attitude control
    if (spin_up && copter.ap.land_complete && motors->armed() && !estimate_settled()) {
        spin_up = false;
        const uint32_t now = AP_HAL::millis();
        if (now - settle_msg_ms > 1000) {
            settle_msg_ms = now;
            gcs().send_text(MAV_SEVERITY_WARNING, "M98: wait, estimate settling (r%.0f p%.0f deg)",
                            (double)degrees(est_roll - ahrs.get_roll_rad()), (double)degrees(est_pitch - ahrs.get_pitch_rad()));
        }
    }
    motors->set_desired_spool_state(spin_up ? AP_Motors::DesiredSpoolState::THROTTLE_UNLIMITED
                                            : AP_Motors::DesiredSpoolState::GROUND_IDLE);
    const bool active = motors->armed() && motors->get_interlock() &&
                        motors->get_spool_state() == AP_Motors::SpoolState::THROTTLE_UNLIMITED;
    if (active && !motors->limit.throttle_lower) {
        set_land_complete(false);
    }

    // ---- pilot input ----
    float roll_ref, pitch_ref;
    const float angle_max = radians(constrain_float(rc_angle_max_deg, 5.0f, 30.0f));
    get_pilot_desired_lean_angles_rad(roll_ref, pitch_ref, angle_max, angle_max);
    const float yaw_stick = rc().has_valid_input() ? channel_yaw->norm_input_dz() : 0.0f;
    if (active) {
        yaw_ref += yaw_stick * radians(constrain_float(rc_yaw_rate_dps, 5.0f, 180.0f)) * G_Dt;
        yaw_ref = constrain_float(yaw_ref, est_yaw - RC_YAW_LEASH_RAD, est_yaw + RC_YAW_LEASH_RAD);
    } else {
        yaw_ref = est_yaw;
    }
    const float pilot_throttle = get_pilot_desired_throttle();

    // ---- the Simulink model, same call as mode 99 ----
    ref_master_switch = active ? 1 : 0;
    in_dashboard dashboard_data = {};
    dashboard_data.time_world = (real_T)((AP_HAL::millis() - start_time) * 0.001f);
    dashboard_data.master_switch = (boolean_T)active;   // off: the model resets its attitude integrators
    dashboard_data.power = 1.0;
    dashboard_data.ref_z = (real_T)RC_REF_Z_M;
    dashboard_data.ref_yaw = (real_T)yaw_ref;
    dashboard_data.ref_pitch = (real_T)pitch_ref;
    dashboard_data.ref_roll = (real_T)roll_ref;

    in_parameters parameter_data = {};
    read_parameters(parameter_data);

    out_controllers controller_outputs = {};
    out_estimators estimator_outputs = {};
    out_sensors sensor_outputs = {};
    labController.step(&dashboard_data, &parameter_data,
                       &controller_outputs, &estimator_outputs, &sensor_outputs);
    est_roll = (float)estimator_outputs.orient_roll;
    est_pitch = (float)estimator_outputs.orient_pitch;
    est_yaw = (float)estimator_outputs.orient_yaw;

    // ---- motors: pilot's collective plus the model's torques through the model's own mixer ----
    const float collective = motors->thr_lin.thrust_to_actuator(pilot_throttle);
    float mot[4] = {};
    if (active) {
        const float tau_r = (float)controller_outputs.cmd_tau_roll;
        const float tau_p = (float)controller_outputs.cmd_tau_pitch;
        const float tau_y = (float)controller_outputs.cmd_tau_yaw;
        if (!isfinite(tau_r) || !isfinite(tau_p) || !isfinite(tau_y)) {
            sup_trip_bits = SUP_NAN;
            gcs().send_text(MAV_SEVERITY_CRITICAL, "M98 SUP %s: model output not finite", supervisor_hands_over(SUP_NAN) ? "HANDOVER" : "CUT");
            supervisor_cut();
            return;
        }
        const auto &P = FCS_model::FCS_model_P;
        const float gain = -(float)P.Vehicle.Motor.thrustToMotorCommand;
        const auto &mix = P.TorqueTotalThrustToThrustPerMot;    // column major: thrust, roll, pitch, yaw
        for (uint8_t m = 0; m < 4; m++) {
            const float diff = gain * (mix[4 + m] * tau_r + mix[8 + m] * tau_p + mix[12 + m] * tau_y);
            mot[m] = constrain_float(collective + diff, (float)P.Vehicle.Motor.minLimit, (float)P.Vehicle.Motor.maxLimit);
        }
    }
    controller_outputs.motor1 = mot[0];
    controller_outputs.motor2 = mot[1];
    controller_outputs.motor3 = mot[2];
    controller_outputs.motor4 = mot[3];

    if (supervisor_check(mot)) {
        model_active = false;
        return;
    }

    set_motor_outputs(controller_outputs);
    model_active = active;

    // ---- keep ArduPilot's own controllers ready to take over ----
    attitude_control->relax_attitude_controllers();
    attitude_control->set_throttle_out(pilot_throttle, true, g.throttle_filt);

    store_telemetry(dashboard_data, parameter_data, controller_outputs, estimator_outputs, sensor_outputs);

    log_model(roll_ref, pitch_ref, controller_outputs, collective, active, 20);
}

/*
 * Runs after the active flight mode, every loop. With M98_AIR set, the model is stepped with its
 * controller off (master switch 0) while another mode flies. The reference filters follow the
 * sticks and the heading, so nothing jumps when mode 98 takes over. The motors are not touched.
 */
void ModeSimulinkRC::background_update()
{
    const Mode::Number active_mode = copter.flightmode->mode_number();
    if (active_mode == Mode::Number::SIMULINK_RC) {
        bg_running = true;      // stepped by run()
        bg_settled_ms = 0;
        return;
    }
    if (rc_air_entry <= 0 || active_mode == Mode::Number::SIMULINK) {
        bg_running = false;     // off, or the model belongs to mode 99
        bg_settled_ms = 0;
        return;
    }
    if (!bg_running) {
        start_model();
        bg_running = true;
    }

    float roll_ref, pitch_ref;
    const float angle_max = radians(constrain_float(rc_angle_max_deg, 5.0f, 30.0f));
    get_pilot_desired_lean_angles_rad(roll_ref, pitch_ref, angle_max, angle_max);
    yaw_ref = est_yaw;

    in_dashboard dashboard_data = {};
    dashboard_data.time_world = (real_T)((AP_HAL::millis() - start_time) * 0.001f);
    dashboard_data.power = 1.0;
    dashboard_data.ref_z = (real_T)RC_REF_Z_M;
    dashboard_data.ref_yaw = (real_T)yaw_ref;
    dashboard_data.ref_pitch = (real_T)pitch_ref;
    dashboard_data.ref_roll = (real_T)roll_ref;

    in_parameters parameter_data = {};
    read_parameters(parameter_data);

    out_controllers controller_outputs = {};
    out_estimators estimator_outputs = {};
    out_sensors sensor_outputs = {};
    labController.step(&dashboard_data, &parameter_data,
                       &controller_outputs, &estimator_outputs, &sensor_outputs);
    est_roll = (float)estimator_outputs.orient_roll;
    est_pitch = (float)estimator_outputs.orient_pitch;
    est_yaw = (float)estimator_outputs.orient_yaw;

    // a not-finite estimate fails this comparison, so it can never be taken as settled
    if (!estimate_settled()) {
        bg_settled_ms = 0;
    } else if (bg_settled_ms == 0) {
        bg_settled_ms = AP_HAL::millis();
    }
    log_model(roll_ref, pitch_ref, controller_outputs, 0.0f, false, 100);
}

void ModeSimulinkRC::log_model(float roll_ref, float pitch_ref, const out_controllers &controller_outputs,
                               float collective, bool active, uint32_t interval_ms)
{
#if HAL_LOGGING_ENABLED
    const uint32_t now = AP_HAL::millis();
    if (now - log_ms >= interval_ms) {
        log_ms = now;
        // references, model estimates (deg) and torques (mN m); compare R,P with ATT.Roll,Pitch
        AP::logger().Write("M98", "TimeUS,DR,DP,DY,R,P,Y,TR,TP,TY,Col,Act", "QffffffffffB",
                           AP_HAL::micros64(),
                           (double)degrees(roll_ref), (double)degrees(pitch_ref), (double)degrees(yaw_ref),
                           (double)degrees(est_roll), (double)degrees(est_pitch), (double)degrees(est_yaw),
                           (double)(controller_outputs.cmd_tau_roll * 1000.0), (double)(controller_outputs.cmd_tau_pitch * 1000.0),
                           (double)(controller_outputs.cmd_tau_yaw * 1000.0),
                           (double)collective, (uint8_t)active);
    }
#endif
}

// true when the model's roll and pitch estimates agree with ArduPilot's
bool ModeSimulinkRC::estimate_settled() const
{
    return fabsf(est_roll - ahrs.get_roll_rad()) < RC_SETTLE_RAD &&
           fabsf(est_pitch - ahrs.get_pitch_rad()) < RC_SETTLE_RAD;
}

void ModeSimulinkRC::output_to_motors()
{
    // spool logic, idle and disarmed output, voltage compensation
    motors->output();

    if (!model_active || !motors->armed() || !motors->get_interlock() ||
        motors->get_spool_state() != AP_Motors::SpoolState::THROTTLE_UNLIMITED) {
        return;
    }
    const float out[4] = {motor_out_1, motor_out_2, motor_out_3, motor_out_4};
    for (uint8_t m = 0; m < 4; m++) {
        motors->rc_write(motor_map[m], out[m]);
    }
}

// leaving mode 98 never disarms: the next mode takes over
void ModeSimulinkRC::exit()
{
    model_active = false;
    ref_master_switch = 0;
    supervisor_report_peaks();
}

// M98_SUP 3: only when the model lost control. Any other limit in the same loop means cut
bool ModeSimulinkRC::supervisor_hands_over(uint16_t trig) const
{
    return sup_action == 3 && (trig & ~(SUP_TILT | SUP_RATE | SUP_NAN)) == 0;
}

void ModeSimulinkRC::supervisor_cut()
{
    model_active = false;
    if (!supervisor_hands_over(sup_trip_bits)) {
        copter.arming.disarm(AP_Arming::Method::CRASH, false);
    }
    set_mode(Mode::Number::STABILIZE, ModeReason::CRASH_FAILSAFE);
}

#endif
